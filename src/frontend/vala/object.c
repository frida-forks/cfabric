#include "vala.h"

#include <stdlib.h>

void vala_clear_object_batches(VUnit *unit) {
    for (size_t i = 0; i < unit->object_batch_count; i++)
        free(unit->object_batches[i].nodes);
    unit->object_batch_count = unit->object_batch_next = 0;
    memset(unit->object_bodies, 0, sizeof(unit->object_bodies));
}

bool vala_core_lowered(VParser *p, const IPCore *core) {
    return core->end_node || p->unit->object_bodies[core - g_cf.cores].end;
}

void vala_save_object_batch(VParser *p, bool final) {
    /* Keep room for the next body and for backend passes that expand nodes. */
    if (!cf_batches_object_ir() || !g_cf.node_count || (!final && g_cf.node_count < MAX_NODES / 2))
        return;

    VUnit *u = p->unit;
    u->object_batches = vala_grow(u->object_batches, &u->object_batch_capacity,
                                  sizeof(*u->object_batches), u->object_batch_count + 1);
    uint32_t index = (uint32_t)u->object_batch_count++;
    VObjectBatch *batch = &u->object_batches[index];
    batch->count = g_cf.node_count;
    batch->nodes = malloc(batch->count * sizeof(*batch->nodes));
    if (!batch->nodes) cf_die(vala_line(p), "Vala: cannot allocate native object batch");
    memcpy(batch->nodes, g_cf.nodes, batch->count * sizeof(*batch->nodes));
    for (uint32_t i = 0; i < g_cf.core_count; i++) {
        IPCore *core = &g_cf.cores[i];
        if (!cf_core_has_body(core)) continue;
        u->object_bodies[i] = (VObjectBody){index, core->start_node, core->end_node};
        core->start_node = core->end_node = 0;
    }
    g_cf.node_count = 0;
}

bool vala_load_object_batch(void *context) {
    VUnit *u = context;
    if (u->object_batch_next == u->object_batch_count) return false;
    size_t index = u->object_batch_next++;
    const VObjectBatch *batch = &u->object_batches[index];
    g_cf.node_count = batch->count;
    g_cf.partial_object_ir = u->object_batch_count > 1;
    memcpy(g_cf.nodes, batch->nodes, batch->count * sizeof(*batch->nodes));
    for (uint32_t i = 0; i < g_cf.core_count; i++) {
        const VObjectBody *body = &u->object_bodies[i];
        IPCore *core = &g_cf.cores[i];
        core->start_node = body->batch == index ? body->first : 0;
        core->end_node = body->batch == index ? body->end : 0;
    }
    return true;
}
