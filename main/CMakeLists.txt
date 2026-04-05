idf_component_register(
    SRCS "non_blocking_socket_example.c"
    INCLUDE_DIRS "."
    REQUIRES
        esp_wifi
        esp_event
        nvs_flash
        lwip
        esp_http_server
        driver
)