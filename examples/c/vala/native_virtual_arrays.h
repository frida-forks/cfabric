#ifndef CFABRIC_VALA_NATIVE_VIRTUAL_ARRAYS_H
#define CFABRIC_VALA_NATIVE_VIRTUAL_ARRAYS_H

#include <glib-object.h>

typedef struct _NativeArraySource NativeArraySource;
typedef struct _NativeArraySourceClass NativeArraySourceClass;
typedef struct _NativeArrayFactory NativeArrayFactory;
typedef struct _NativeArrayFactoryInterface NativeArrayFactoryInterface;

struct _NativeArraySource {
    GObject parent_instance;
};

struct _NativeArraySourceClass {
    GObjectClass parent_class;
    gint *(*samples)(NativeArraySource *, gsize *, gint, gsize, gint *, GError **);
    gint *(*matrix)(NativeArraySource *, gint, gint *, gint *);
    gchar **(*names)(NativeArraySource *);
};

struct _NativeArrayFactoryInterface {
    GTypeInterface parent_iface;
    guint8 *(*preview)(NativeArrayFactory *, guint *);
    gchar **(*labels)(NativeArrayFactory *, gchar **, gint);
};

GType native_array_source_get_type(void);
GType native_array_factory_get_type(void);
#define NATIVE_ARRAYS_SOURCE_CLASS(klass) \
    G_TYPE_CHECK_CLASS_CAST((klass), native_array_source_get_type(), NativeArraySourceClass)
NativeArraySource *native_array_source_new(void);
NativeArraySource *native_array_source_construct(GType);
gint *native_array_source_samples(NativeArraySource *, gsize *, gint, gsize, gint *, GError **);
gint *native_array_source_matrix(NativeArraySource *, gint, gint *, gint *);
gchar **native_array_source_names(NativeArraySource *);
gint native_array_call_samples(NativeArraySource *, gint, gboolean);
gint native_array_call_matrix(NativeArraySource *);
gint native_array_call_factory(NativeArrayFactory *);
gchar **native_array_counted_labels(gboolean, gint *);

#endif
