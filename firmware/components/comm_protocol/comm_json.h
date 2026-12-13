#pragma once
#include "cJSON.h"
#include "aq_core.h"

bool   comm_json_to_config(const cJSON *d, aq_config_t *c, const char **err);
cJSON *comm_config_to_json(const aq_config_t *c, uint8_t v);
cJSON *comm_status_to_json(const aq_status_t *st, const aq_config_t *c, uint8_t v);
