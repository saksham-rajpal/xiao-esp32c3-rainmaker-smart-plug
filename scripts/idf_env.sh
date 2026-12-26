#!/usr/bin/env bash
# Activate Native ESP-IDF v6.0.1 and allow online ESP Component Registry resolution.
# Usage: source scripts/idf_env.sh

# shellcheck disable=SC1090
source "$HOME/.espressif/tools/activate_idf_v6.0.1.sh"
# Unset local-only storage override so idf-component-manager can resolve esp_rainmaker >= 2.3.1
unset IDF_COMPONENT_LOCAL_STORAGE_URL
