idf_component_register(SRCS "main.c"
    PRIV_REQUIRES app_config app_net app_feed app_sound app_ui
        esp_iris esp_mosaico_app_recovery mbedtls nvs_flash log)
