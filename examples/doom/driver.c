/* doomgeneric's real entry point: it records argv for M_CheckParm(), allocates
 * the framebuffer and calls D_DoomMain(). */
void doomgeneric_Create(int argc, char **argv);

int main(int argc, char **argv) {
    doomgeneric_Create(argc, argv);
    return 0;
}
