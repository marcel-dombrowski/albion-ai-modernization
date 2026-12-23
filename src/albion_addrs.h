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
#define G_MODULE_STACK_INDEX          0x0033EEEEu  /* Depth of the module stack: 1 on a map, more in menus and windows */
#define G_MODULE_STACK                0x00379164u  /* 30-byte entries: +2 module type (u8), +4 screen type (u16) */
#define G_RESTART_GAME_FLAG           0x00347132u
#define G_QUIT_GAME_FLAG              0x00347122u
#define G_MAP_ACTIVE                  0x00334BD4u  /* 0 while a map is being left or loaded */

/* Screen and window layout */
#define G_VESA_MODE100_WIDTH          0x0033FD6Au
#define G_VESA_MODE100_HEIGHT         0x0033FD6Cu
#define G_SCREEN_WIDTH                0x00347124u
#define G_FORBIDDEN_X                 0x00347126u
#define G_FORBIDDEN_Y                 0x00347128u
#define G_SCREEN_HEIGHT               0x0034712Au
#define G_PANEL_Y                     0x00347138u
#define G_SCREEN_SURFACE              0x0034709Cu  /* Off-screen copy of the screen: +4 width, +6 height (u16), +10 pixels (u32) */
#define G_WINDOW_CORNERS              0x00338690u  /* Corners of the window frame: 4 pictures, 16x16 */
#define G_CLASS_POPUP_MENU            0x0033F846u  /* Kind of the area that is a pop-up menu */
#define G_WINDOW_MODULE_FN            0x002767BEu  /* In the module entry (+10) of every window */
#define G_SHADE_WINDOW                0x0037D35Cu  /* Colour table: the shadow of a window */
#define G_SHADE_TEXT_WINDOW           0x0037D25Cu  /* Colour table: inside and shadow of a text window */
#define G_AREA_STACK_INDEX            0x0033EEEAu
#define G_AREA_STACK                  0x00379E8Cu  /* 8-byte entries: x, y, w, h (u16); a text window has two: frame, text */
#define G_ROOT_AREA                   0x00379FDCu  /* x, y, w, h of the whole screen, also the first entry of G_AREA_STACK */
#define G_MOUSE_LIMIT_X               0x0037D0E4u  /* The mouse stays left of this */
#define G_SLAB_HANDLE                 0x00347094u  /* Handle of the 360x240 stone background bitmap */
#define G_SLAB_SURFACE                0x003470F4u

/* Keyboard and mouse */
#define G_KEY_STATE                   0x0033FF24u  /* One byte per DOS scancode */
#define G_MOUSE_Y                     0x00383604u
#define G_MOUSE_X                     0x00383608u
#define G_MOUSE_PTR_GTO               0x00383610u  /* Current cursor graphic */
#define G_MOUSE_MIN_Y                 0x00383614u
#define G_MOUSE_MAX_Y                 0x00383618u
#define G_MOUSE_MIN_X                 0x0038361Cu
#define G_MOUSE_MAX_X                 0x00383620u
#define G_POINTER_STACK_INDEX         0x0033EEDCu  /* The game's stack of pointers; the top one is shown */
#define G_POINTER_STACK               0x0037966Cu  /* u32 each, to 12-byte definitions: hot spot, size, pixels */
#define G_POINTER_GTOS                0x0037968Cu  /* Two graphics that the shown pointer is built in by turns */
#define G_POINTER_GTO_TOGGLE          0x0037D0CEu  /* Which one is shown now */
#define POINTER_GTO_SIZE              0x400u
#define POINTER_WALK_FIRST            0x00337C38u  /* Definitions of the walking arrows of the 2D maps */
#define POINTER_WALK_LAST             0x00337C98u
#define G_MOUSE_HIDDEN                0x0038369Au  /* Hide counter; the cursor is drawn when it is 0 */

/* Mouse areas */
#define G_MOUSE_AREA_NODES            0x00379280u  /* Node pointers by id */
#define G_AREA_TREE_INDEX             0x0033EEECu  /* One tree of areas for the screen, one more per window */
#define G_AREA_TREES                  0x00379254u  /* 6-byte entries: id of the first area (u16) */
#define G_CLICK_Y                     0x0037D0D8u  /* Where the last mouse event happened */
#define G_CLICK_X                     0x0037D0DAu
#define G_MAP2D_AREA_ID               0x003479AEu
#define G_PANEL_AREA_ID               0x003530E8u  /* mouse area of the panel; the portraits and buttons are inside */

#define G_PORTRAITS_AREA_ID           0x003530ECu
#define G_STATUS_AREA_ID              0x003530EEu  /* The line of text beside the portraits */

/* Party and map */
#define G_MAP_NR                      0x00353B32u  /* PARTY_DATA.Map_nr */
#define G_PARTY_X                     0x00353B34u  /* PARTY_DATA.X */
#define G_PARTY_Y                     0x00353B36u  /* PARTY_DATA.Y */
#define G_ACTIVE_MEMBER               0x00353CBCu  /* Active party slot, 1..6 */
#define G_PARTY_MEMBERS               0x00353CBEu  /* Six u16 character ids, 0 = empty */
#define G_PORTRAIT_HANDLES            0x0035973Cu  /* u32 per party slot, 1-based */
#define G_MAP_TILES_OFFSET            0x00347974u  /* From the start of the loaded map data to its tiles */
#define G_MAP_HANDLE                  0x00347980u  /* Handle of the loaded map data */
#define G_IS_3D_MAP                   0x0034799Cu  /* 1 = 3D map, 0 = 2D map */
#define G_SCROLL_X                    0x0034A356u  /* 2D map scroll position in pixels */
#define G_SCROLL_Y                    0x0034A35Au
#define G_MAP_WINDOW_X                0x0034A44Au  /* First visible 2D map tile */
#define G_MAP_WINDOW_Y                0x0034A44Cu
#define G_MAP2D_VIEW_W                0x0034A446u  /* Size of the 2D map view in pixels */
#define G_MAP2D_VIEW_H                0x0034A448u
#define G_MAP2D_MAP_TILES_W           0x0034799Au  /* Width of the whole map in tiles */
#define G_MAP2D_MAP_TILES_H           0x00347994u
#define G_MAP2D_VIEW_ROWS             0x0034A444u  /* Tile rows needed for it: (height + 31) / 16 */
#define G_MAP2D_SURFACE               0x0034A334u  /* The scroll buffer that the 2D map is drawn into */
#define G_MAP2D_SCRIPT_CAMERA         0x00334D3Cu  /* Not 0 while a script moves the 2D view */
#define G_MAP_CHAINS_OFFSET           0x00347548u  /* From the start of the loaded map data: first event of each chain, u16 */
#define MAP2D_CHAINS                  250u
#define G_MAP_EVENTS_OFFSET           0x0034796Cu
#define G_MAP_ZONES_OFFSET            0x00347970u
#define G_CHEST_OPEN_BITS             0x003594BAu  /* One bit per chest and door number: unlocked */
#define G_DOOR_OPEN_BITS              0x00359537u
#define G_CHAIN_OFF_BITS              0x00353E1Au  /* One bit per chain, MAP2D_CHAINS for each map: switched off */
#define G_VNPCS_ACTIVE                0x00334BD4u
#define G_VNPC_TYPE                   0x00359C5Cu  /* Live NPC records, 128 bytes each */
#define G_VNPC_TRIGGERS               0x00359C69u
#define G_VNPC_EVENT                  0x00359C6Bu
#define G_VNPC_NUMBER                 0x00359C6Fu  /* 0 = unused record */
#define G_VNPC_X                      0x00359C82u
#define G_VNPC_Y                      0x00359C84u
#define G_VNPC_PICTURE                0x00359C8Au
#define G_VNPC_FRAME                  0x00359C8Eu
#define G_VNPC_LEFT                   0x00359CAAu  /* i32 where it is drawn, in pixels of the map */
#define G_VNPC_BOTTOM                 0x00359CAEu
#define G_VNPC_WIDTH                  0x00359CB2u
#define G_VNPC_HEIGHT                 0x00359CB4u

/* Dialogue */
#define G_IN_DIALOGUE                 0x0035E5BEu
#define G_DIALOGUE_CHAR_INDEX         0x0035E5C0u
#define G_DIALOGUE_CHAR_TYPE          0x0035E5C2u  /* 0 = party member, 1 = NPC */

/* 3D camera */
#define G_CAM3D_X                     0x0034A480u  /* 16.16 fixed point */
#define G_CAM3D_484                   0x0034A484u  /* Changes as the player moves; exact meaning unverified */
#define G_CAM3D_Y                     0x0034A488u
#define G_CAM3D_ANGLE                 0x0034A48Cu  /* 16.16 fixed point, 0x4000 = 360 degrees */
#define G_CAM3D_X_INT                 0x0034A482u  /* i32 whole part of X (fraction: u16 at G_CAM3D_X) */
#define G_CAM3D_Y_FRAC                0x0034A486u  /* u16 fraction of Y (whole part: i32 at G_CAM3D_Y) */
#define G_CAM3D_HEIGHT                0x0034A490u
#define G_CAM3D_HORIZON_Y             0x0034A492u  /* Vertical look, -94..+93 */
#define G_SKY_RISE                    0x0034A494u  /* i16 rows from the horizon up to the top of the sky picture */
#define G_SKY_REPEATS                 0x0034A496u  /* u16 times the sky picture is repeated around 360 degrees */
#define G_SKY_COLOR                   0x0034A498u  /* u8 palette index around the sky picture */
#define G_GROUND_COLOR                0x0034A499u  /* u8 palette index between horizon and a low sky picture */
#define G_VIEW3D_FLAGS                0x0034A47Cu  /* Bit 0: ceilings are sorted like walls, at their own height */
#define G_CEILING_AT_WALL_TOP         0x0033FFAAu  /* u8, only for sorted ceilings: 1 = at wall height */
#define G_VIEW3D_TILES                0x0033FFDCu  /* i32 view distance in tiles */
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
#define G_VIEW3D_FOCAL_X              0x00340004u  /* i32 pixels per unit of sideways slope */
#define G_VIEW3D_FOCAL_Y              0x00340008u  /* i32 pixels per unit of upward slope */
#define G_VIEW3D_NEAR                 0x00340000u  /* i32 nothing closer than this is drawn */
#define G_VIEW3D_CLICK                0x00340010u  /* u32 clicked place for the next drawing to look up, or 0: u8 marker
                                                      colour, u16 x at +2, u16 y at +4; from +6: what was found there */
#define G_VIEW3D_CHANGED              0x00340014u  /* u8, 1 = work out again what depends on focal length and horizon */
#define G_VIEW3D_HALF_WIDTH           0x0033FFE0u  /* i32 tiles to each side at the view distance */
#define G_VIEW3D_MAP_W                0x0033FFE8u  /* i32 size of the map in tiles */
#define G_VIEW3D_MAP_H                0x0033FFECu
#define G_NPC_STATE                   0x00359C71u  /* u8, 0x80 bytes apart: 0x14 = the NPC's picture is animated */
#define G_VIEW3D_BUFFER               0x0033FFB0u  /* u32 the pixels of the 3D view, 8 bit */
#define G_VIEW3D_STRIDE               0x00396D04u  /* u32 bytes per row there */
#define G_FOG_COLOR                   0x0034A4BCu  /* u16 palette index of things beyond the view distance */
#define G_SHADE_SCALE                 0x0034A4C8u  /* i16 distance factor for G_SHADE_ROWS, follows the light */
#define G_WALL_SIDE_SHADE             0x0034A4CAu  /* i16 rows added per wall side: north, west, south, east */
#define G_SHADE_ROWS                  0x0034A4DEu  /* i8 x 1024: distance to row of the shade table */
#define G_SKY_PTR                     0x0034A4D2u
#define G_SKY_WIDTH                   0x0034A4D6u
#define G_SKY_HEIGHT                  0x0034A4D8u
#define G_WALL_TEXTURES               0x0034A8ECu  /* 9 descriptor pointers per wall */
#define G_OBJECT_TEXTURES             0x0034EBF4u  /* 8 descriptor pointers per object */
#define G_WALL_OFFSETS                0x003500E4u  /* u32 offsets into the labyrinth data */
#define G_FLOOR_TEXTURES              0x003501D4u  /* 8 descriptors of 10 bytes per floor */
#define G_WALL_STATE                  0x00351173u  /* u8 per wall, 1-based */
#define G_LABDATA_HANDLE              0x003511B0u
#define G_ANIM_PINGPONG               0x00351254u  /* Animation steps, 8 x 6 bytes per frame count from 3 */
#define G_ANIM_LOOP                   0x00351374u  /* Animation steps, 8 x 6 bytes per frame count from 2 */
#define G_SHADE_TABLE_HANDLE          0x003511B4u
#define G_WALL_COUNT                  0x003511C2u
#define G_FLOOR_COUNT                 0x003511C4u
#define G_OBJECT_GROUP_COUNT          0x003511C8u
#define G_OBJECT_COUNT                0x003511CAu

/* Functions */
#define FN_MAP2D_ALLOC_VIEW           0x00217C31u  /* Allocates the scroll buffer and centres the view on the party */
#define FN_FREE_SCROLL_BUFFER         0x0026C786u  /* EAX = scroll buffer */
#define FN_SAVE_GAME_STATE            0x00224842u  /* EAX = slot, EDX = name; returns 1 if it worked */

/* Hooks: 3D view */
#define HOOK_VIEW3D_DRAW              0x00294A76u  /* Sets up the camera and draws the 3D view with the game's own renderer */
#define HOOK_VIEW3D_DRAWN             0x00294C84u  /* Done */

/* Hooks: Game flow */
#define HOOK_GAME_START               0x00210D74u  /* New game / load dispatcher */
#define HOOK_MAIN_LOOP                0x00210DE5u  /* In the outer game loop, a safe point to call into the game */
#define HOOK_UPDATE_POINTER           0x00275E9Fu  /* First call in every round of every loop, those of windows too */
#define HOOK_SHOW_MOUSE_PTR           0x0028A6F0u  /* EAX = GTO */
#define HOOK_DUPLICATE_SYSTEM_TEXT    0x00243E9Du  /* Parsing SYSTEXTS, number already used. [EBP-0xC] = number */
#define HOOK_INIT_SCREEN_LAYOUT       0x002112DCu
#define HOOK_MODULE_INIT              0x00275687u  /* EAX = entry just pushed on the module stack */
#define HOOK_MODULE_DRAW              0x0027574Du  /* Draws the top module */
#define HOOK_MODULE_SCREEN_TYPE       0x002758CAu  /* AX = new screen type of the top module */
#define HOOK_MAP2D_INIT               0x00213399u  /* The 2D map view size was just set */
#define HOOK_MAP2D_UPDATE             0x00217D10u  /* Scrolls and redraws the 2D map */
#define HOOK_MAP2D_TO_SCREEN          0x0026CF2Bu  /* ESI = scroll buffer, EAX = rows to show, EDI = x */
#define HOOK_MAP2D_TO_SCREEN_END      0x0026CF50u  /* after that copy */
#define HOOK_SURFACE_TO_SCREEN_CLIP   0x00287DB3u  /* EDX = right limit for the surface at [EBP-0x4C] */
#define HOOK_WHOLE_SURFACE_TO_SCREEN  0x00287914u  /* the surface at [EBP-0x1C] fills the screen */
#define HOOK_COPY_SURFACE             0x0029251Du  /* EAX, EBX, ECX = source, x, y; EDX = target; stack: w, h, x, y */
#define HOOK_MAP2D_TO_BUFFER          0x0026D0AAu  /* EAX = scroll buffer, EDX = rows to copy, EBX = x */
/* Places that use positions in the 2D map view as screen positions, or the reverse. They differ
   when a map narrower than the screen is shown in the middle. */
#define HOOK_MAP2D_MOUSE_AREA         0x0021365Bu  /* EBX = x of the new mouse area */
#define HOOK_MAP2D_MOUSE_DIRECTION    0x002141F6u  /* EAX = mouse x, to a walking direction */
#define HOOK_MAP2D_MARK_TILE          0x00213F33u  /* EAX = mouse x, to the tile to mark */
#define HOOK_MAP2D_MARK_DRAW          0x00213FDBu  /* [EBP-8] = x of the tile frame */
#define HOOK_MAP2D_FULL_RECT          0x00213B49u  /* [EBP-8] = rectangle for the mouse */
#define HOOK_MAP2D_PARTY_RECT         0x00214196u  /* [EBP-0x18] = rectangle for the mouse */
#define HOOK_MAP2D_TILE_POS           0x0021458Du  /* [EBP-0x14] = x of a map tile */
#define HOOK_MAP2D_ANIM_CLIP_A        0x0026C2F9u  /* EDX = right edge for animations */
#define HOOK_MAP2D_ANIM_CLIP_B        0x0026C321u
#define HOOK_MAP2D_ANIM_SPRITES       0x002183F5u  /* ECX = scroll x, for sprites in front of them */
#define HOOK_MAIN_MENU                0x0023374Du
#define HOOK_DRAW_MAIN_MENU           0x00233868u  /* Draws the stone background and title picture */
#define HOOK_OPTIONS_OPEN             0x00233DFDu
#define HOOK_OPTIONS_CLOSE            0x00233E6Cu
#define HOOK_DO_POPUP_MENU            0x002782C1u  /* EDX = y position */
#define HOOK_FIGHT_START_ROUND        0x00257152u  /* The "Start round!" button */
#define HOOK_FLIP_SCREEN              0x00287734u  /* Called in every round of the game loop */
#define HOOK_OPEN_SCREEN              0x00286A74u  /* EDX = screen flags */

/* Hooks: Dialogue text (TTS) */
#define HOOK_EVENT_TEXT_PARTY         0x0023A602u
#define HOOK_EVENT_TEXT_NPC           0x0023A69Du
#define HOOK_EVENT_TEXT_ACTIVE        0x0023A7D6u
#define HOOK_SCRIPT_TEXT_PARTY        0x0026B37Cu
#define HOOK_SCRIPT_TEXT_NPC          0x0026B481u
#define HOOK_SCRIPT_TEXT_ACTIVE       0x0026B580u
#define HOOK_TEXT_WINDOW              0x0027DC07u  /* EAX = text */
#define HOOK_CONVERSATION_MAP_DRAWN   0x002469B8u  /* Drawing a conversation: only the map so far */
#define HOOK_CONVERSATION_DRAWN       0x00246D82u  /* ... and now everything that stays on the screen */
#define HOOK_SHADE_RECT               0x002705A9u  /* EAX = surface, EDX = x, EBX = y, ECX = w, stack: h, colour table */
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
