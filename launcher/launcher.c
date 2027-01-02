/* SPDX-License-Identifier: MIT
 * NX Uploader AI - launcher stub
 */
// launcher.c
//
// Tiny shell that stays in hbmenu forever and never needs updating.
// It reads sdmc:/NXUploaderAI/current.txt (one line: path to the real
// application NRO) and hands off to it with envSetNextLoad. The actual
// app lives outside /switch so hbmenu lists only this stub.
//
// If the pointer file is missing or the target doesn't exist, a fallback
// core path is tried; on total failure a message is shown.

#include <switch.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

#define POINTER_PATH "sdmc:/NXUploaderAI/current.txt"
#define CORE_PREFIX  "sdmc:/NXUploaderAI/"
#define FALLBACK     CORE_PREFIX "NXUploaderAI-core.nro"

static void wait_exit(void){
    padConfigureInput(1, HidNpadStyleSet_NpadStandard);
    PadState pad;
    padInitializeDefault(&pad);
    printf("\n按 + 退出\n");
    consoleUpdate(NULL);
    while (appletMainLoop()){
        padUpdate(&pad);
        if (padGetButtonsDown(&pad) & HidNpadButton_Plus) break;
        svcSleepThread(100'000'000ull);
    }
}

int main(int argc, char **argv){
    (void)argc; (void)argv;

    consoleInit(NULL);
    printf("\x1b[2;2HNX Uploader AI\n\x1b[4;2H正在加载核心程序…\n");
    consoleUpdate(NULL);

    char core[512] = FALLBACK;
    FILE *f = fopen(POINTER_PATH, "r");
    if (f){
        char line[512];
        if (fgets(line, sizeof(line), f)){
            line[strcspn(line, "\r\n")] = 0;
            // only accept targets inside the core directory
            if (strncmp(line, CORE_PREFIX, strlen(CORE_PREFIX)) == 0 &&
                strlen(line) > strlen(CORE_PREFIX)){
                snprintf(core, sizeof(core), "%s", line);
            }
        }
        fclose(f);
    }

    struct stat st;
    if (stat(core, &st) != 0){
        printf("\x1b[6;2H\x1b[31m找不到核心程序：\n\x1b[7;2H%.70s\n\x1b[9;2H请把 NXUploaderAI-core.nro 放入 sdmc:/NXUploaderAI/", core);
        consoleUpdate(NULL);
        wait_exit();
        consoleExit(NULL);
        return 1;
    }

    Result rc = envSetNextLoad(core, NULL);
    if (R_FAILED(rc)){
        printf("\x1b[6;2H\x1b[31m启动失败：0x%x\n\x1b[9;2H%.70s", (unsigned)rc, core);
        consoleUpdate(NULL);
        wait_exit();
        consoleExit(NULL);
        return 1;
    }

    consoleExit(NULL);
    return 0;
}
