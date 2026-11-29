/* doomgeneric's real entry point: it records argv for M_CheckParm(), allocates
 * the framebuffer and calls D_DoomMain(). */
void doomgeneric_Create(int argc, char **argv);
void doomgeneric_Tick(void);

int main(int argc, char **argv) {
    doomgeneric_Create(argc, argv);   /* records argv, allocates the framebuffer,
                                       * runs D_DoomMain() up to one tick */
    for (;;) doomgeneric_Tick();      /* the platform pump: one frame per call */
    return 0;
}
