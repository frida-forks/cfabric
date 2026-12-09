#include "native_virtual_delegates.h"

G_DEFINE_TYPE(NativeCallbackSource, native_callback_source, G_TYPE_OBJECT)
G_DEFINE_INTERFACE(NativeCallbackFactory, native_callback_factory, G_TYPE_OBJECT)

static gint released;

static gint apply(gint number, gpointer target, gdouble scale) {
    return (gint)(number * scale) + *(gint *)target;
}

static void release(gpointer target) {
    released++;
    g_free(target);
}

static NativeSlotTransform make(NativeCallbackSource *self, gpointer *target, gint offset,
                                GDestroyNotify *destroy, GError **error) {
    *target = NULL;
    *destroy = NULL;
    if (offset == -2) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "native virtual error");
        return NULL;
    }
    if (offset < 0) return NULL;
    gint *data = g_new(gint, 1);
    *data = self->offset + offset;
    *target = data;
    *destroy = release;
    return apply;
}

static NativeSlotTransform peek(NativeCallbackSource *self, gpointer *target) {
    *target = &self->offset;
    return apply;
}

static void native_callback_source_class_init(NativeCallbackSourceClass *klass) {
    klass->make = make;
    klass->peek = peek;
}

static void native_callback_source_init(NativeCallbackSource *self) {
    self->offset = 2;
}

static void native_callback_factory_default_init(NativeCallbackFactoryInterface *iface) {
    (void)iface;
}

NativeCallbackSource *native_callback_source_new(void) {
    return native_callback_source_construct(native_callback_source_get_type());
}

NativeCallbackSource *native_callback_source_construct(GType type) {
    return g_object_new(type, NULL);
}

NativeSlotTransform native_callback_source_make(NativeCallbackSource *self, gpointer *target, gint offset,
                                                GDestroyNotify *destroy, GError **error) {
    NativeCallbackSourceClass *klass = (NativeCallbackSourceClass *)G_OBJECT_GET_CLASS(self);
    return klass->make(self, target, offset, destroy, error);
}

NativeSlotTransform native_callback_source_peek(NativeCallbackSource *self, gpointer *target) {
    NativeCallbackSourceClass *klass = (NativeCallbackSourceClass *)G_OBJECT_GET_CLASS(self);
    return klass->peek(self, target);
}

gint native_virtual_call_source(NativeCallbackSource *self, gint offset) {
    gpointer target = NULL;
    GDestroyNotify destroy = NULL;
    GError *error = NULL;
    NativeSlotTransform callback = native_callback_source_make(self, &target, offset, &destroy, &error);
    gint result = callback ? callback(20, target, 2.0) : -1;
    if (destroy) destroy(target);
    if (error) {
        result = g_error_matches(error, G_FILE_ERROR, G_FILE_ERROR_FAILED) ? -2 : -3;
        g_error_free(error);
    }
    return result;
}

gint native_virtual_call_peek(NativeCallbackSource *self) {
    gpointer target = self;
    NativeSlotTransform callback = native_callback_source_peek(self, &target);
    return callback ? callback(20, target, 2.0) : target == NULL ? -1 : -2;
}

gint native_virtual_call_factory(NativeCallbackFactory *self, gint offset) {
    NativeCallbackFactoryInterface *iface =
        G_TYPE_INSTANCE_GET_INTERFACE(self, native_callback_factory_get_type(), NativeCallbackFactoryInterface);
    gpointer target = NULL;
    GDestroyNotify destroy = NULL;
    NativeSlotTransform callback = iface->build(self, offset, &target, &destroy);
    gint result = callback ? callback(20, target, 2.0) : -1;
    if (destroy) destroy(target);
    return result;
}

gint native_virtual_call_view(NativeCallbackFactory *self) {
    NativeCallbackFactoryInterface *iface =
        G_TYPE_INSTANCE_GET_INTERFACE(self, native_callback_factory_get_type(), NativeCallbackFactoryInterface);
    gpointer target = NULL;
    NativeSlotTransform callback = iface->view(self, &target);
    return callback ? callback(20, target, 2.0) : -1;
}

gint native_virtual_released(void) {
    return released;
}
