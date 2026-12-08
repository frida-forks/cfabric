#ifndef CF_VALA_CLI_H
#define CF_VALA_CLI_H

#include "frontend/frontend.h"

enum { VALA_HEADER, VALA_VAPI, VALA_GIR, VALA_OUTPUT_COUNT };

typedef struct {
    const char *vapidir[32];
    unsigned vapidir_count;
    const char *c_headers[32];
    unsigned c_header_count;
    const char *api_output[VALA_OUTPUT_COUNT];
    const char *api_name[VALA_OUTPUT_COUNT];
    const char *library_name;
    const char *library_file;
} ValaCli;

extern ValaCli vala_cli;

bool vala_cli_option_has_arg(const char *arg);
CfFrontendOption vala_cli_option(int argc, char **argv, int *index);
void vala_cli_help_topic(void);
void vala_cli_prepare_api(bool shared_vala);
bool vala_has_header_bridges(void);
bool vala_compile_header_bridges(const char *source, const char *object);

#endif
