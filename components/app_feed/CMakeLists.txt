idf_component_register(SRCS "feed_model.c" "feed_service.c"
    INCLUDE_DIRS "include"
    REQUIRES esp_common espressif__cjson
    PRIV_REQUIRES app_net esp_timer log)
