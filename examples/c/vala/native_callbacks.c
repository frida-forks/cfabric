#include <stddef.h>

typedef int (*Transform)(int, void *, double);
typedef void (*Destroy)(void *);

static Transform pending;
static Destroy release_pending;
static void *pending_data;

int transform_now(int input, Transform transform, double scale, void *data) {
	return transform(input, data, scale);
}

void save_transform(void *data, Destroy release, Transform transform) {
	if (release_pending) {
		Destroy previous = release_pending;
		void *previous_data = pending_data;
		release_pending = NULL;
		pending = NULL;
		pending_data = NULL;
		previous(previous_data);
	}
	pending = transform;
	release_pending = release;
	pending_data = data;
}

int run_transform(int input, double scale) {
	return pending ? pending(input, pending_data, scale) : -1;
}

void clear_transform(void) {
	save_transform(NULL, NULL, NULL);
}
