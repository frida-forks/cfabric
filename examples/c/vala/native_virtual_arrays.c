#include "native_virtual_arrays.h"

G_DEFINE_TYPE(NativeArraySource, native_array_source, G_TYPE_OBJECT)
G_DEFINE_INTERFACE(NativeArrayFactory, native_array_factory, G_TYPE_OBJECT)

static gint *samples(NativeArraySource *self, gsize *length, gint first, gsize count,
                     gint *more, GError **error) {
    (void)self;
    if (length) *length = 0;
    if (first < 0 || count == 0) {
        g_set_error_literal(error, G_FILE_ERROR, G_FILE_ERROR_FAILED, "samples unavailable");
        return NULL;
    }
    gint *values = g_new(gint, 2);
    values[0] = first;
    values[1] = more[0];
    if (length) *length = 2;
    return values;
}

static gint *matrix(NativeArraySource *self, gint offset, gint *rows, gint *columns) {
    (void)self;
    gint *values = g_new(gint, 1);
    values[0] = offset;
    if (rows) *rows = 1;
    if (columns) *columns = 1;
    return values;
}

static gchar **names(NativeArraySource *self) {
    (void)self;
    static gchar *values[] = {"base", NULL};
    return values;
}

static void native_array_source_class_init(NativeArraySourceClass *klass) {
    klass->samples = samples;
    klass->matrix = matrix;
    klass->names = names;
}

static void native_array_source_init(NativeArraySource *self) {
    (void)self;
}

static void native_array_factory_default_init(NativeArrayFactoryInterface *iface) {
    (void)iface;
}

NativeArraySource *native_array_source_new(void) {
    return native_array_source_construct(native_array_source_get_type());
}

NativeArraySource *native_array_source_construct(GType type) {
    return g_object_new(type, NULL);
}

gint *native_array_source_samples(NativeArraySource *self, gsize *length, gint first, gsize count,
                                 gint *more, GError **error) {
    NativeArraySourceClass *klass = (NativeArraySourceClass *)G_OBJECT_GET_CLASS(self);
    return klass->samples(self, length, first, count, more, error);
}

gint *native_array_source_matrix(NativeArraySource *self, gint offset, gint *rows, gint *columns) {
    NativeArraySourceClass *klass = (NativeArraySourceClass *)G_OBJECT_GET_CLASS(self);
    return klass->matrix(self, offset, rows, columns);
}

gchar **native_array_source_names(NativeArraySource *self) {
    NativeArraySourceClass *klass = (NativeArraySourceClass *)G_OBJECT_GET_CLASS(self);
    return klass->names(self);
}

gint native_array_call_samples(NativeArraySource *self, gint first, gboolean want_length) {
    gsize length = 0;
    gint more[] = {21};
    GError *error = NULL;
    gint *values = native_array_source_samples(self, want_length ? &length : NULL, first, 1, more, &error);
    gint result = -1;
    if (error) {
        if (!values && length == 0 && g_error_matches(error, G_FILE_ERROR, G_FILE_ERROR_FAILED)) result = -2;
        g_error_free(error);
    } else if (values && (!want_length || length == 2)) {
        result = values[0] + values[1];
    }
    g_free(values);
    return result;
}

gint native_array_call_matrix(NativeArraySource *self) {
    gint rows = 0, columns = 0;
    gint *values = native_array_source_matrix(self, 20, &rows, &columns);
    gint result = values && rows == 2 && columns == 2 ? values[0] + values[3] : -1;
    g_free(values);
    return result;
}

gint native_array_call_factory(NativeArrayFactory *self) {
    NativeArrayFactoryInterface *iface =
        G_TYPE_INSTANCE_GET_INTERFACE(self, native_array_factory_get_type(), NativeArrayFactoryInterface);
    guint length = 0;
    guint8 *values = iface->preview(self, &length);
    gchar *requested[] = {"twenty", NULL};
    gchar **labels = iface->labels(self, requested, 1);
    gint result = -1;
    if (labels) {
        if (values && length == 2 && !labels[2] &&
            g_str_equal(labels[0], "twenty") && g_str_equal(labels[1], "twenty-two"))
            result = values[0] + values[1];
        g_free(labels[0]);
        g_free(labels[1]);
        g_free(labels);
    }
    return result;
}

gchar **native_array_counted_labels(gboolean terminated, gint *length) {
    gchar **labels = g_new0(gchar *, 4);
    labels[0] = g_strdup("twenty");
    labels[1] = g_strdup("twenty-two");
    if (!terminated) labels[2] = "past the counted result";
    *length = 2;
    return labels;
}
