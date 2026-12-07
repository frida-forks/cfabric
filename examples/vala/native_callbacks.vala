[CCode (instance_pos = 1.5)]
delegate int Transform (int input, double scale);

extern int transform_now (int input,
    [CCode (delegate_target_pos = -1)] Transform transform, double scale);
extern void save_transform (
    [CCode (delegate_target_pos = 0.1)] owned Transform? transform);
extern int run_transform (int input, double scale);
extern void clear_transform ();

void schedule_transform () {
    int calls = 0;
    save_transform ((input, scale) => {
        calls++;
        return (int)(input * scale) + calls;
    });
}

void main () {
    print ("%d\n", transform_now (20, (input, scale) => (int)(input * scale), 2.0));
    schedule_transform ();
    print ("%d\n", run_transform (20, 2.0));
    print ("%d\n", run_transform (20, 2.0));
    clear_transform ();
}
