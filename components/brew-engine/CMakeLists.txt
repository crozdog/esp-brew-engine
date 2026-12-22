idf_component_register(SRCS "brew-engine.cpp"
                    INCLUDE_DIRS "."
                    REQUIRES driver nvs_flash esp_http_server esp_http_client mbedtls onewire_bus mqtt settings-manager app_update esp_lcd esp_system
                    EMBED_FILES "index.html.gz" "manifest.json" "logo.svg.gz")