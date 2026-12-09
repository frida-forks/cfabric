#ifndef CFABRIC_VALA_NATIVE_VIRTUAL_DELEGATES_H
#define CFABRIC_VALA_NATIVE_VIRTUAL_DELEGATES_H

#include <glib-object.h>

typedef gint (*NativeSlotTransform)(gint number, gpointer target, gdouble scale);
typedef struct _NativeCallbackSource NativeCallbackSource;
typedef struct _NativeCallbackSourceClass NativeCallbackSourceClass;
typedef struct _NativeCallbackFactory NativeCallbackFactory;
typedef struct _NativeCallbackFactoryInterface NativeCallbackFactoryInterface;

struct _NativeCallbackSource {
    GObject parent_instance;
    gint offset;
};

struct _NativeCallbackSourceClass {
    GObjectClass parent_class;
    NativeSlotTransform (*make)(NativeCallbackSource *, gpointer *, gint, GDestroyNotify *, GError **);
    NativeSlotTransform (*peek)(NativeCallbackSource *, gpointer *);
};

struct _NativeCallbackFactoryInterface {
    GTypeInterface parent_iface;
    NativeSlotTransform (*build)(NativeCallbackFactory *, gint, gpointer *, GDestroyNotify *);
    NativeSlotTransform (*view)(NativeCallbackFactory *, gpointer *);
};

GType native_callback_source_get_type(void);
GType native_callback_factory_get_type(void);
#define NATIVE_VIRTUAL_CALLBACK_SOURCE_CLASS(klass) \
    G_TYPE_CHECK_CLASS_CAST((klass), native_callback_source_get_type(), NativeCallbackSourceClass)
NativeCallbackSource *native_callback_source_new(void);
NativeCallbackSource *native_callback_source_construct(GType);
NativeSlotTransform native_callback_source_make(NativeCallbackSource *, gpointer *, gint, GDestroyNotify *, GError **);
NativeSlotTransform native_callback_source_peek(NativeCallbackSource *, gpointer *);
gint native_virtual_call_source(NativeCallbackSource *, gint offset);
gint native_virtual_call_peek(NativeCallbackSource *);
gint native_virtual_call_factory(NativeCallbackFactory *, gint offset);
gint native_virtual_call_view(NativeCallbackFactory *);
gint native_virtual_released(void);

#endif
