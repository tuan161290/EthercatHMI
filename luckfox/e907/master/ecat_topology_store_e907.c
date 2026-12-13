/*
 * Saved topology on the E907 (ecat_topology.h load/save/erase): the E907 has no storage of its own,
 * so Linux keeps the topology and hands it over before the master starts (ehmi_topology_set());
 * Accept and Forget are passed back to Linux to store (ehmi_topology_changed()).
 */
#include <string.h>
#include "ecat_topology.h"
#include "ehmi_master.h"

static ecat_topology_t s_topo;
static ecat_topo_meta_t s_meta;
static bool s_have;

void ehmi_topology_set(const ecat_topology_t *topo, const ecat_topo_meta_t *meta)
{
    if (topo == NULL) {
        s_have = false;
        return;
    }
    s_topo = *topo;
    s_meta = *meta;
    s_have = true;
}

esp_err_t ecat_topology_load(ecat_topology_t *out, ecat_topo_meta_t *meta)
{
    if (!s_have) {
        return ESP_ERR_NOT_FOUND;
    }
    *out = s_topo;
    *meta = s_meta;
    return ESP_OK;
}

esp_err_t ecat_topology_save(const ecat_topology_t *topo, const ecat_topo_meta_t *meta)
{
    s_topo = *topo;
    s_meta = *meta;
    s_have = true;
    ehmi_topology_changed(&s_topo, &s_meta);
    return ESP_OK;
}

esp_err_t ecat_topology_erase(void)
{
    s_have = false;
    ehmi_topology_changed(NULL, NULL);
    return ESP_OK;
}
