#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"
#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_http_server.h"
#include "nvs_flash.h"
#include "lwip/ip_addr.h"
#include "driver/gpio.h"
#include "driver/ledc.h"
#include "soc/soc.h"
#include "soc/rtc_cntl_reg.h"

#define WIFI_SSID      "sidd"
#define WIFI_PASS      "12345678"
#define WIFI_MAX_RETRY 5
#define LED_PIN        GPIO_NUM_2
#define BUZZER_PIN     GPIO_NUM_25

#define LEDC_TIMER     LEDC_TIMER_0
#define LEDC_MODE      LEDC_LOW_SPEED_MODE
#define LEDC_CHANNEL   LEDC_CHANNEL_0
#define LEDC_DUTY_RES  LEDC_TIMER_13_BIT
#define LEDC_DUTY      4096

static const char *TAG = "PIANO";
static EventGroupHandle_t wifi_event_group;
#define WIFI_CONNECTED_BIT BIT0
#define WIFI_FAIL_BIT      BIT1
static int wifi_retry = 0;
static uint32_t uptime_sec = 0;

/* ================================================================
 * BUZZER PWM
 * ================================================================ */
static void buzzer_init(void)
{
    ledc_timer_config_t timer = {
        .speed_mode      = LEDC_MODE,
        .timer_num       = LEDC_TIMER,
        .duty_resolution = LEDC_DUTY_RES,
        .freq_hz         = 440,
        .clk_cfg         = LEDC_AUTO_CLK,
    };
    ledc_timer_config(&timer);

    ledc_channel_config_t ch = {
        .speed_mode = LEDC_MODE,
        .channel    = LEDC_CHANNEL,
        .timer_sel  = LEDC_TIMER,
        .intr_type  = LEDC_INTR_DISABLE,
        .gpio_num   = BUZZER_PIN,
        .duty       = 0,
        .hpoint     = 0,
    };
    ledc_channel_config(&ch);
}

static void buzzer_play(uint32_t freq)
{
    if (freq == 0) {
        ledc_set_duty(LEDC_MODE, LEDC_CHANNEL, 0);
        ledc_update_duty(LEDC_MODE, LEDC_CHANNEL);
        return;
    }
    ledc_set_freq(LEDC_MODE, LEDC_TIMER, freq);
    ledc_set_duty(LEDC_MODE, LEDC_CHANNEL, LEDC_DUTY);
    ledc_update_duty(LEDC_MODE, LEDC_CHANNEL);
}

/* ================================================================
 * HTML
 * ================================================================ */
static const char *HTML = R"(
<!DOCTYPE html><html><head>
<meta charset='UTF-8'>
<meta name='viewport' content='width=device-width,initial-scale=1'>
<title>ESP32 Piano</title>
<style>
  body{margin:0;background:#111;color:#eee;font-family:Arial;text-align:center;padding:20px;}
  h1{color:#f0a500;font-size:1.6em;margin-bottom:4px;}
  .sub{color:#555;font-size:0.75em;letter-spacing:0.2em;margin-bottom:24px;}
  .info{display:flex;gap:12px;justify-content:center;flex-wrap:wrap;margin-bottom:24px;}
  .card{background:#1e1e1e;border:1px solid #333;border-radius:8px;padding:10px 20px;min-width:100px;}
  .card .v{font-size:1.3em;color:#f0a500;font-weight:bold;}
  .card .l{font-size:0.65em;color:#555;letter-spacing:0.15em;}

  /* Piano */
  .piano-wrap{overflow-x:auto;padding-bottom:10px;}
  .piano{position:relative;display:inline-flex;height:180px;margin:0 auto;}
  .w{width:42px;height:180px;background:#f5f0e8;border:1px solid #999;border-top:none;
     border-radius:0 0 5px 5px;cursor:pointer;position:relative;z-index:1;margin-right:1px;
     display:flex;align-items:flex-end;justify-content:center;padding-bottom:6px;
     font-size:0.55em;color:#aaa;user-select:none;transition:background 0.06s;}
  .w:hover,.w.on{background:#ffe080;}
  .b{width:26px;height:112px;background:#1a1a1a;border:1px solid #000;border-top:none;
     border-radius:0 0 4px 4px;cursor:pointer;position:absolute;top:0;z-index:2;
     display:flex;align-items:flex-end;justify-content:center;padding-bottom:4px;
     font-size:0.5em;color:#555;user-select:none;transition:background 0.06s;}
  .b:hover,.b.on{background:#7a5c00;}

  /* Songs */
  .songs{background:#1a1a1a;border:1px solid #333;border-radius:10px;
         padding:16px;max-width:700px;margin:20px auto;}
  .songs h2{font-size:0.8em;color:#f0a500;letter-spacing:0.2em;margin-bottom:12px;}
  .sbwrap{display:flex;flex-wrap:wrap;gap:8px;justify-content:center;margin-bottom:12px;}
  .sb{background:transparent;border:1px solid #444;color:#aaa;padding:6px 14px;
      border-radius:6px;cursor:pointer;font-size:0.8em;transition:all 0.2s;}
  .sb:hover,.sb.sel{border-color:#f0a500;color:#f0a500;background:rgba(240,165,0,0.08);}
  .crow{display:flex;gap:10px;justify-content:center;align-items:center;flex-wrap:wrap;}
  .pb{padding:8px 20px;border:none;border-radius:6px;cursor:pointer;font-size:0.82em;font-weight:bold;}
  #bplay{background:#f0a500;color:#111;}
  #bstop{background:#2a1a1a;border:1px solid #662222;color:#e08080;}
  .tlabel{font-size:0.72em;color:#555;}
  input[type=range]{accent-color:#f0a500;width:90px;}
  #tval{color:#f0a500;font-size:0.82em;min-width:50px;}

  #notedisp{margin-top:16px;font-size:2em;color:#f0a500;min-height:2.4em;
            text-shadow:0 0 16px rgba(240,165,0,0.5);}
  footer{margin-top:40px;font-size:0.68em;color:#333;letter-spacing:0.2em;}
</style>
</head><body>

<h1>ESP32 VIRTUAL PIANO</h1>
<div class='sub'>ALTROBYTE AUTOMATION PVT. LTD.</div>

<div class='info'>
  <div class='card'><div class='l'>UPTIME</div><div class='v' id='upt'>--</div></div>
  <div class='card'><div class='l'>FREE HEAP</div><div class='v' id='heap'>--</div></div>
  <div class='card'><div class='l'>NOTE</div><div class='v' id='curnote'>--</div></div>
</div>

<div class='piano-wrap'><div class='piano' id='piano'></div></div>
<div id='notedisp'></div>

<div class='songs'>
  <h2>CLASSICAL MUSIC PLAYER</h2>
  <div class='sbwrap' id='sbwrap'></div>
  <div class='crow'>
    <button class='pb' id='bplay'>&#9654; PLAY</button>
    <button class='pb' id='bstop'>&#9632; STOP</button>
    <span class='tlabel'>TEMPO</span>
    <input type='range' id='tslider' min='50' max='200' value='120'>
    <span id='tval'>120 BPM</span>
  </div>
</div>

<footer>ALTROBYTE AUTOMATION &nbsp;|&nbsp; ESP32 IoT PLATFORM</footer>

<script>
const NF={
  C4:262,Cs4:277,D4:294,Ds4:311,E4:330,F4:349,
  Fs4:370,G4:392,Gs4:415,A4:440,As4:466,B4:494,
  C5:523,Cs5:554,D5:587,Ds5:622,E5:659,F5:698,
  Fs5:740,G5:784,Gs5:831,A5:880,As5:932,B5:988,C6:1047
};

const WK=[
  {n:'C4',kb:'a'},{n:'D4',kb:'s'},{n:'E4',kb:'d'},{n:'F4',kb:'f'},
  {n:'G4',kb:'g'},{n:'A4',kb:'h'},{n:'B4',kb:'j'},{n:'C5',kb:'k'},
  {n:'D5',kb:'l'},{n:'E5',kb:';'},{n:'F5',kb:'z'},{n:'G5',kb:'x'},
  {n:'A5',kb:'c'},{n:'B5',kb:'v'},{n:'C6',kb:'b'}
];
const BK=[
  {n:'Cs4',kb:'w',after:'C4'},{n:'Ds4',kb:'e',after:'D4'},
  {n:'Fs4',kb:'t',after:'F4'},{n:'Gs4',kb:'y',after:'G4'},
  {n:'As4',kb:'u',after:'A4'},{n:'Cs5',kb:'o',after:'C5'},
  {n:'Ds5',kb:'p',after:'D5'},{n:'Fs5',kb:'[',after:'F5'},
  {n:'Gs5',kb:']',after:'G5'},{n:'As5',kb:'\\',after:'A5'}
];

const SONGS={
  "Fur Elise":[
    ['E5',.5],['Ds5',.5],['E5',.5],['Ds5',.5],['E5',.5],['B4',.5],['D5',.5],['C5',.5],
    ['A4',1],['C4',.5],['E4',.5],['A4',.5],['B4',1],['E4',.5],['Gs4',.5],['B4',.5],
    ['C5',1],['E4',.5],['E5',.5],['Ds5',.5],['E5',.5],['Ds5',.5],['E5',.5],['B4',.5],
    ['D5',.5],['C5',.5],['A4',1],['C4',.5],['E4',.5],['A4',.5],['B4',1],['E4',.5],
    ['C5',.5],['B4',.5],['A4',1.5]
  ],
  "Ode to Joy":[
    ['E4',1],['E4',1],['F4',1],['G4',1],['G4',1],['F4',1],['E4',1],['D4',1],
    ['C4',1],['C4',1],['D4',1],['E4',1],['E4',1.5],['D4',.5],['D4',2],
    ['E4',1],['E4',1],['F4',1],['G4',1],['G4',1],['F4',1],['E4',1],['D4',1],
    ['C4',1],['C4',1],['D4',1],['E4',1],['D4',1.5],['C4',.5],['C4',2]
  ],
  "Twinkle Twinkle":[
    ['C4',1],['C4',1],['G4',1],['G4',1],['A4',1],['A4',1],['G4',2],
    ['F4',1],['F4',1],['E4',1],['E4',1],['D4',1],['D4',1],['C4',2],
    ['G4',1],['G4',1],['F4',1],['F4',1],['E4',1],['E4',1],['D4',2],
    ['C4',1],['C4',1],['G4',1],['G4',1],['A4',1],['A4',1],['G4',2],
    ['F4',1],['F4',1],['E4',1],['E4',1],['D4',1],['D4',1],['C4',2]
  ],
  "Jingle Bells":[
    ['E4',1],['E4',1],['E4',2],['E4',1],['E4',1],['E4',2],
    ['E4',1],['G4',1],['C4',1],['D4',1],['E4',4],
    ['F4',1],['F4',1],['F4',1],['F4',1],['E4',1],['E4',1],['E4',1],['E4',1],
    ['G4',1],['G4',1],['F4',1],['D4',1],['C4',4]
  ],
  "Happy Birthday":[
    ['C4',.75],['C4',.25],['D4',1],['C4',1],['F4',1],['E4',2],
    ['C4',.75],['C4',.25],['D4',1],['C4',1],['G4',1],['F4',2],
    ['C4',.75],['C4',.25],['C5',1],['A4',1],['F4',1],['E4',1],['D4',2],
    ['As4',.75],['As4',.25],['A4',1],['F4',1],['G4',1],['F4',2]
  ],
  "Canon in D":[
    ['D4',2],['A4',2],['B4',2],['Fs4',2],
    ['G4',2],['D4',2],['G4',2],['A4',2],
    ['D4',1],['E4',1],['Fs4',1],['G4',1],['A4',1],['G4',1],['Fs4',1],['E4',1],
    ['D4',1],['Cs4',1],['D4',1],['E4',1],['Fs4',2],['D4',2],
    ['G4',1],['Fs4',1],['G4',1],['A4',1],['B4',2],['G4',2],
    ['A4',4]
  ]
};

/* ---- HTTP helpers ---- */
function play(freq){
  fetch('/play?f='+freq).catch(()=>{});
  document.getElementById('curnote').textContent = freq+'Hz';
}
function stop(){
  fetch('/stop').catch(()=>{});
  document.getElementById('curnote').textContent='--';
}

/* ---- Piano build ---- */
const wpos={};
function buildPiano(){
  const p=document.getElementById('piano');
  WK.forEach((k,i)=>{
    const el=document.createElement('div');
    el.className='w'; el.dataset.n=k.n;
    el.innerHTML=k.n+'<br><small>'+k.kb+'</small>';
    el.addEventListener('mousedown',()=>pressNote(k.n));
    el.addEventListener('mouseup',  ()=>relNote(k.n));
    el.addEventListener('mouseleave',()=>relNote(k.n));
    el.addEventListener('touchstart',(e)=>{e.preventDefault();pressNote(k.n);});
    el.addEventListener('touchend',  (e)=>{e.preventDefault();relNote(k.n);});
    p.appendChild(el); wpos[k.n]=i;
  });
  BK.forEach(k=>{
    const i=wpos[k.after]; if(i===undefined)return;
    const el=document.createElement('div');
    el.className='b'; el.dataset.n=k.n;
    el.style.left=(i*43+27)+'px';
    el.innerHTML=k.n.replace('s','#')+'<br><small>'+k.kb+'</small>';
    el.addEventListener('mousedown',()=>pressNote(k.n));
    el.addEventListener('mouseup',  ()=>relNote(k.n));
    el.addEventListener('mouseleave',()=>relNote(k.n));
    el.addEventListener('touchstart',(e)=>{e.preventDefault();pressNote(k.n);});
    el.addEventListener('touchend',  (e)=>{e.preventDefault();relNote(k.n);});
    p.appendChild(el);
  });
}

const held=new Set();
function pressNote(n){
  held.add(n);
  play(NF[n]||0);
  document.querySelector('[data-n="'+n+'"]')?.classList.add('on');
  document.getElementById('notedisp').textContent=n.replace('s','#');
}
function relNote(n){
  held.delete(n);
  document.querySelector('[data-n="'+n+'"]')?.classList.remove('on');
  if(held.size===0){stop();document.getElementById('notedisp').textContent='';}
}

/* ---- Keyboard ---- */
const km={};
[...WK,...BK].forEach(k=>km[k.kb]=k.n);
document.addEventListener('keydown',e=>{if(!e.repeat&&km[e.key])pressNote(km[e.key]);});
document.addEventListener('keyup',  e=>{if(km[e.key])relNote(km[e.key]);});

/* ---- Song player ---- */
let selSong=Object.keys(SONGS)[0], tempo=120, playing=false, timers=[];

function buildSongBtns(){
  const w=document.getElementById('sbwrap');
  Object.keys(SONGS).forEach(name=>{
    const b=document.createElement('button');
    b.className='sb'+(name===selSong?' sel':'');
    b.textContent=name;
    b.onclick=()=>{
      selSong=name;
      document.querySelectorAll('.sb').forEach(x=>x.classList.remove('sel'));
      b.classList.add('sel');
      stopSong();
    };
    w.appendChild(b);
  });
}

function playSong(){
  stopSong(); playing=true;
  document.getElementById('bplay').textContent='▶ PLAYING...';
  const song=SONGS[selSong], bms=60000/tempo;
  let t=0;
  song.forEach(([note,beats],i)=>{
    const dur=beats*bms;
    timers.push(setTimeout(()=>{
      play(NF[note]||0);
      document.querySelectorAll('.w,.b').forEach(x=>x.classList.remove('on'));
      document.querySelector('[data-n="'+note+'"]')?.classList.add('on');
      document.getElementById('notedisp').textContent=note.replace('s','#');
      timers.push(setTimeout(()=>{
        stop();
        document.querySelector('[data-n="'+note+'"]')?.classList.remove('on');
      }, dur*0.82));
      if(i===song.length-1){
        timers.push(setTimeout(()=>{
          playing=false;
          document.getElementById('bplay').textContent='▶ PLAY';
          document.getElementById('notedisp').textContent='';
        },dur));
      }
    },t));
    t+=dur;
  });
}

function stopSong(){
  timers.forEach(clearTimeout); timers=[];
  playing=false; stop();
  document.querySelectorAll('.w,.b').forEach(x=>x.classList.remove('on'));
  document.getElementById('notedisp').textContent='';
  document.getElementById('bplay').textContent='▶ PLAY';
}

document.getElementById('bplay').onclick=playSong;
document.getElementById('bstop').onclick=stopSong;
document.getElementById('tslider').oninput=function(){
  tempo=+this.value;
  document.getElementById('tval').textContent=tempo+' BPM';
  if(playing){stopSong();playSong();}
};

/* ---- Status poll every 3s ---- */
function pollStatus(){
  fetch('/status').then(r=>r.json()).then(d=>{
    document.getElementById('upt').textContent=d.uptime+'s';
    document.getElementById('heap').textContent=d.heap+'KB';
  }).catch(()=>{});
}
setInterval(pollStatus,3000); pollStatus();

buildPiano(); buildSongBtns();
</script>
</body></html>
)";

/* ================================================================
 * HANDLERS
 * ================================================================ */
static esp_err_t root_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    httpd_resp_send(req, HTML, strlen(HTML));
    return ESP_OK;
}

static esp_err_t play_handler(httpd_req_t *req)
{
    char query[32] = {0};
    uint32_t freq = 0;
    if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
        char val[16] = {0};
        if (httpd_query_key_value(query, "f", val, sizeof(val)) == ESP_OK) {
            freq = (uint32_t)atoi(val);
        }
    }
    buzzer_play(freq);
    ESP_LOGI(TAG, "play freq=%lu", freq);
    httpd_resp_set_type(req, "text/plain");
    httpd_resp_sendstr(req, "ok");
    return ESP_OK;
}

static esp_err_t stop_handler(httpd_req_t *req)
{
    buzzer_play(0);
    httpd_resp_set_type(req, "text/plain");
    httpd_resp_sendstr(req, "ok");
    return ESP_OK;
}

static esp_err_t status_handler(httpd_req_t *req)
{
    char buf[64];
    snprintf(buf, sizeof(buf), "{\"uptime\":%lu,\"heap\":%lu}",
             uptime_sec, esp_get_free_heap_size() / 1024);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, buf);
    return ESP_OK;
}

/* ================================================================
 * UPTIME TASK
 * ================================================================ */
static void uptime_task(void *arg)
{
    while (1) { vTaskDelay(pdMS_TO_TICKS(1000)); uptime_sec++; }
}

/* ================================================================
 * START SERVER
 * ================================================================ */
static void start_server(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    httpd_handle_t server = NULL;
    httpd_start(&server, &config);

    httpd_uri_t root   = {"/",       HTTP_GET, root_handler,   NULL};
    httpd_uri_t play   = {"/play",   HTTP_GET, play_handler,   NULL};
    httpd_uri_t stopU  = {"/stop",   HTTP_GET, stop_handler,   NULL};
    httpd_uri_t status = {"/status", HTTP_GET, status_handler, NULL};

    httpd_register_uri_handler(server, &root);
    httpd_register_uri_handler(server, &play);
    httpd_register_uri_handler(server, &stopU);
    httpd_register_uri_handler(server, &status);

    ESP_LOGI(TAG, "Server ready!");
}

/* ================================================================
 * WI-FI
 * ================================================================ */
static void wifi_event_handler(void *arg, esp_event_base_t base,
                               int32_t event_id, void *event_data)
{
    if (base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START)
        esp_wifi_connect();
    else if (base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        if (wifi_retry < WIFI_MAX_RETRY) { esp_wifi_connect(); wifi_retry++; }
        else xEventGroupSetBits(wifi_event_group, WIFI_FAIL_BIT);
    } else if (base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = (ip_event_got_ip_t *)event_data;
        ESP_LOGI(TAG, "IP: " IPSTR, IP2STR(&e->ip_info.ip));
        wifi_retry = 0;
        xEventGroupSetBits(wifi_event_group, WIFI_CONNECTED_BIT);
    }
}

static void wifi_init(void)
{
    wifi_event_group = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_sta();
    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL, NULL));
    wifi_config_t wifi_config = {
        .sta = {.ssid = WIFI_SSID, .password = WIFI_PASS,
                .threshold.authmode = WIFI_AUTH_WPA2_PSK},
    };
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());
    EventBits_t bits = xEventGroupWaitBits(wifi_event_group,
        WIFI_CONNECTED_BIT | WIFI_FAIL_BIT, pdFALSE, pdFALSE, portMAX_DELAY);
    if (bits & WIFI_FAIL_BIT) { ESP_LOGE(TAG, "WiFi failed!"); esp_restart(); }
}

/* ================================================================
 * APP MAIN
 * ================================================================ */
void app_main(void)
{
    WRITE_PERI_REG(RTC_CNTL_BROWN_OUT_REG, 0);

    printf("\n========================================\n");
    printf("  ESP32 Virtual Piano — Altrobyte\n");
    printf("  Open browser -> ESP32 IP address\n");
    printf("========================================\n\n");

    gpio_reset_pin(LED_PIN);
    gpio_set_direction(LED_PIN, GPIO_MODE_OUTPUT);
    gpio_set_level(LED_PIN, 0);

    buzzer_init();

    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES ||
        ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    wifi_init();
    xTaskCreate(uptime_task, "uptime", 2048, NULL, 5, NULL);
    start_server();
}