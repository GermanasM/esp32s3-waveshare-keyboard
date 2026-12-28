#pragma once

typedef enum {
    DIAG_STARTUP = 1,
    DIAG_UI,
    DIAG_TOUCH,
    DIAG_FRAME,
} diag_stage_t;

void reset_diag_init(void);
void reset_diag_stage(diag_stage_t stage);
