#ifndef ALBION_ADDRS_H
#define ALBION_ADDRS_H

/*
 * Guest addresses in Albion v1.38's relocated MAIN.EXE (see tools/le_loader.py).
 *
 *   G_*     game variables
 *   FN_*    game functions the port calls
 *   HOOK_*  code addresses the port intercepts in the main loop
 *
 * tools/x86_lifter.py reads every HOOK_* line below, so that generated code always returns to
 * the main loop at a hook. After adding or changing one, run install.sh again.
 */

/* Module system */
#define G_LOAD_GAME_NR                0x00334584u  /* Save slot to load on restart (99 also skips the intro cutscene) */
#define G_MODULE_STACK_INDEX          0x0033EEEEu  /* Depth of the module stack; 0 is the outer game loop */
#define G_MODULE_STACK                0x00379164u  /* 30-byte entries: +2 module type (u8), +4 screen type (u16) */
#define G_RESTART_GAME_FLAG           0x00347132u

/* Screen and window layout */
#define G_VESA_MODE100_WIDTH          0x0033FD6Au
#define G_VESA_MODE100_HEIGHT         0x0033FD6Cu
#define G_SCREEN_WIDTH                0x00347124u
#define G_FORBIDDEN_X                 0x00347126u
#define G_FORBIDDEN_Y                 0x00347128u
#define G_SCREEN_HEIGHT               0x0034712Au
#define G_PANEL_Y                     0x00347138u
#define G_SCREEN_SURFACE              0x0034709Cu  /* Off-screen copy of the screen: +4 width, +6 height (u16), +10 pixels (u32) */
#define G_SLAB_HANDLE                 0x00347094u  /* Handle of the 360x240 stone background bitmap */

/* Keyboard and mouse */
#define G_KEY_STATE                   0x0033FF24u  /* One byte per DOS scancode */
#define G_MOUSE_Y                     0x00383604u
#define G_MOUSE_X                     0x00383608u
#define G_MOUSE_PTR_GTO               0x00383610u  /* Current cursor graphic */
#define G_MOUSE_MIN_Y                 0x00383614u
#define G_MOUSE_MAX_Y                 0x00383618u
#define G_MOUSE_MIN_X                 0x0038361Cu
#define G_MOUSE_MAX_X                 0x00383620u
#define G_MOUSE_HIDDEN                0x0038369Au  /* Hide counter; the cursor is drawn when it is 0 */

/* Party and map */
#define G_MAP_NR                      0x00353B32u  /* PARTY_DATA.Map_nr */
#define G_PARTY_X                     0x00353B34u  /* PARTY_DATA.X */
#define G_PARTY_Y                     0x00353B36u  /* PARTY_DATA.Y */
#define G_ACTIVE_MEMBER               0x00353CBCu  /* Active party slot, 1..6 */
#define G_PARTY_MEMBERS               0x00353CBEu  /* Six u16 character ids, 0 = empty */
#define G_PORTRAIT_HANDLES            0x0035973Cu  /* u32 per party slot, 1-based */
#define G_MAP_HANDLE                  0x00347980u  /* Handle of the loaded map data */
#define G_IS_3D_MAP                   0x0034799Cu  /* 1 = 3D map, 0 = 2D map */
#define G_SCROLL_X                    0x0034A356u  /* 2D map scroll position in pixels */
#define G_SCROLL_Y                    0x0034A35Au
#define G_MAP_WINDOW_X                0x0034A44Au  /* First visible 2D map tile */
#define G_MAP_WINDOW_Y                0x0034A44Cu
#define G_VNPC_TYPE                   0x00359C5Cu  /* Live NPC records, 128 bytes each */
#define G_VNPC_TRIGGERS               0x00359C69u
#define G_VNPC_EVENT                  0x00359C6Bu

/* Dialogue */
#define G_IN_DIALOGUE                 0x0035E5BEu
#define G_DIALOGUE_CHAR_INDEX         0x0035E5C0u
#define G_DIALOGUE_CHAR_TYPE          0x0035E5C2u  /* 0 = party member, 1 = NPC */

/* 3D camera */
#define G_CAM3D_X                     0x0034A480u  /* 16.16 fixed point */
#define G_CAM3D_484                   0x0034A484u  /* Changes as the player moves; exact meaning unverified */
#define G_CAM3D_Y                     0x0034A488u
#define G_CAM3D_ANGLE                 0x0034A48Cu  /* 16.16 fixed point, 0x4000 = 360 degrees */
#define G_CAM3D_HEIGHT                0x0034A490u
#define G_CAM3D_HORIZON_Y             0x0034A492u  /* Vertical look, -94..+93 */
#define G_VIEW3D_WIDTH                0x0034A49Au
#define G_WALL3D_HEIGHT               0x0034A49Eu
#define G_SQUARE3D_SIZE               0x0034A4A0u

/* 3D labyrinth data */
#define G_OBJECT_GROUPS_PTR           0x0034A4A2u  /* 66 bytes each */
#define G_FLOORS_PTR                  0x0034A4A6u  /* 10 bytes each */
#define G_OBJECTS_PTR                 0x0034A4AAu  /* 16 bytes each */
#define G_NPCS3D_PTR                  0x0034A4B2u  /* 12 bytes each */
#define G_NPCS3D_COUNT                0x0034A4B6u
#define G_MAP3D_TILES_PTR             0x0034A4B8u  /* 3 bytes per tile: wall or object group, floor, ceiling */
#define G_SKY_PTR                     0x0034A4D2u
#define G_SKY_WIDTH                   0x0034A4D6u
#define G_SKY_HEIGHT                  0x0034A4D8u
#define G_WALL_TEXTURES               0x0034A8ECu  /* 9 descriptor pointers per wall */
#define G_OBJECT_TEXTURES             0x0034EBF4u  /* 8 descriptor pointers per object */
#define G_WALL_OFFSETS                0x003500E4u  /* u32 offsets into the labyrinth data */
#define G_FLOOR_TEXTURES              0x003501D4u  /* 8 descriptors of 10 bytes per floor */
#define G_WALL_STATE                  0x00351173u  /* u8 per wall, 1-based */
#define G_LABDATA_HANDLE              0x003511B0u
#define G_SHADE_TABLE_HANDLE          0x003511B4u
#define G_WALL_COUNT                  0x003511C2u
#define G_FLOOR_COUNT                 0x003511C4u
#define G_OBJECT_GROUP_COUNT          0x003511C8u
#define G_OBJECT_COUNT                0x003511CAu

/* Functions */
#define FN_SAVE_GAME_STATE            0x00224842u  /* EAX = slot, EDX = name */
#define FN_GET_EVENT_TRIGGERS         0x00231EBDu  /* EAX = x, EDX = y, EBX = 0xFFFF */
#define FN_SEARCH_2D_NPC              0x00242593u  /* EAX = x, EDX = y */
#define FN_SHOW_MOUSE_PTR             0x0028A798u  /* EAX = GTO */

/* Hooks: Game flow */
#define HOOK_GAME_START               0x00210D74u  /* New game / load dispatcher */
#define HOOK_MAIN_LOOP                0x00210DE5u  /* Top of the outer game loop, a safe point to call into the game */
#define HOOK_DUPLICATE_SYSTEM_TEXT    0x00243E9Du  /* Parsing SYSTEXTS, number already used. [EBP-0xC] = number */
#define HOOK_INIT_SCREEN_LAYOUT       0x002112DCu
#define HOOK_MAIN_MENU                0x0023374Du
#define HOOK_DRAW_MAIN_MENU           0x00233868u  /* Draws the stone background and title picture */
#define HOOK_OPTIONS_OPEN             0x00233DFDu
#define HOOK_OPTIONS_CLOSE            0x00233E6Cu
#define HOOK_DO_POPUP_MENU            0x002782C1u  /* EDX = y position */
#define HOOK_OPEN_SCREEN              0x00286A74u  /* EDX = screen flags */

/* Hooks: Dialogue text (TTS) */
#define HOOK_EVENT_TEXT_PARTY         0x0023A602u
#define HOOK_EVENT_TEXT_NPC           0x0023A69Du
#define HOOK_EVENT_TEXT_ACTIVE        0x0023A7D6u
#define HOOK_SCRIPT_TEXT_PARTY        0x0026B37Cu
#define HOOK_SCRIPT_TEXT_NPC          0x0026B481u
#define HOOK_SCRIPT_TEXT_ACTIVE       0x0026B580u
#define HOOK_TEXT_WINDOW              0x0027DC07u  /* EAX = text */
#define HOOK_TEXT_WINDOW_PORTRAIT     0x0027DE99u  /* EAX = text */
#define HOOK_DISPLAY_TEXT_AND_WAIT    0x00295742u  /* EDX = text, EBX = wait flag */

/* Hooks: Miles AIL/32 sound library */
#define HOOK_AIL_SET_PREFERENCE       0x0028C2D4u
#define HOOK_AIL_INSTALL_DIG_INI      0x0028D3FEu
#define HOOK_AIL_UNINSTALL_DIG_DRIVER 0x0028D5DCu
#define HOOK_AIL_ALLOCATE_SAMPLE_HANDLE 0x0028D649u
#define HOOK_AIL_RELEASE_SAMPLE_HANDLE 0x0028D82Du
#define HOOK_AIL_INIT_SAMPLE          0x0028D89Au
#define HOOK_AIL_SET_SAMPLE_ADDRESS   0x0028DA0Du
#define HOOK_AIL_START_SAMPLE         0x0028DB11u
#define HOOK_AIL_END_SAMPLE           0x0028DC58u
#define HOOK_AIL_SET_SAMPLE_VOLUME    0x0028DCC5u
#define HOOK_AIL_SET_SAMPLE_PLAYBACK_RATE 0x0028DD3Bu
#define HOOK_AIL_SET_SAMPLE_PAN       0x0028DDB1u
#define HOOK_AIL_SET_SAMPLE_LOOP_COUNT 0x0028DE27u
#define HOOK_AIL_SAMPLE_STATUS        0x0028DE9Du
#define HOOK_AIL_STARTUP              0x0028E316u
#define HOOK_AIL_INSTALL_MDI_INI      0x0028EF3Au
#define HOOK_AIL_UNINSTALL_MDI_DRIVER 0x0028F10Cu
#define HOOK_AIL_ALLOCATE_SEQUENCE_HANDLE 0x0028F179u
#define HOOK_AIL_RELEASE_SEQUENCE_HANDLE 0x0028F25Eu
#define HOOK_AIL_INIT_SEQUENCE        0x0028F2CBu
#define HOOK_AIL_START_SEQUENCE       0x0028F3C4u
#define HOOK_AIL_STOP_SEQUENCE        0x0028F431u
#define HOOK_AIL_RESUME_SEQUENCE      0x0028F49Eu
#define HOOK_AIL_END_SEQUENCE         0x0028F50Bu
#define HOOK_AIL_SET_SEQUENCE_VOLUME  0x0028F5FAu
#define HOOK_AIL_SET_SEQUENCE_LOOP_COUNT 0x0028F67Cu
#define HOOK_AIL_SEQUENCE_STATUS      0x0028F6F2u
#define HOOK_AIL_SET_GTL_FILENAME_PREFIX 0x0028FDBFu
#define HOOK_AIL_CREATE_WAVE_SYNTHESIZER 0x002910B7u
#define HOOK_AIL_DESTROY_WAVE_SYNTHESIZER 0x002911BFu

#endif /* ALBION_ADDRS_H */
