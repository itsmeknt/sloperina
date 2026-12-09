/* Memfiles (memfiles_v2): save and load snapshots using the game's own GameData binary serializer,
 * ResetGimmick (fast same-map reload), clean silent area reload, and direct AI camera traversal. */
#ifndef OOTGZ_MEMFILE_H
#define OOTGZ_MEMFILE_H

#include <stdbool.h>
#include <stdint.h>

#define MEMFILE_SLOTS     5
#define MEMFILE_NAME_MAX  30 /* an exported memfile's name (its file: <name>.szm) */
#define MEMFILE_FILES_MAX 128 /* folders and .szm files listed, in one folder */
#define MEMFILE_FOLDER_LEN 128 /* a folder's path in sloperinaGZ/memfiles (folders in folders) */
#define MEMFILE_EXT       ".szm"
#define MEMFILE_DIR_NAME  "memfiles" /* in sloperinaGZ/ on the SD card */

extern bool memfile_session;     /* restore unsaved session fields (memfilefields.h) too */
extern bool memfile_fast_reload; /* reset actors in place via ResetGimmick on same map & age */
extern bool memfile_actors;      /* restore scene actors' positions, rotations, HP and dead/alive state */

int         memfile_slot(void);
void        memfile_set_slot(int s);
bool        memfile_save(int s);
/* What "put Link back where a watch log row had him" puts back besides him (replayplace.h): the player camera's own
 * view and orbit fields (the part a memfile's camera restore writes, packed: the view, then {@offset, size} runs the
 * way camera_put writes them), and Probe C's held anchor, cleared so the game rescan the ground at his new spot on
 * its next tick instead of keeping the one it had where he was. */
#define MEMFILE_CAMERA_BYTES 132 /* 0x28 view + 0x5C of orbit fields */
bool memfile_camera_take(uint8_t out[MEMFILE_CAMERA_BYTES]);
bool memfile_camera_put(const uint8_t in[MEMFILE_CAMERA_BYTES]);
/* The game's own "the camera's target is Link's new spot, jump to it" (player_camera_arrive), which a memfile's fast
 * load does after an in-place move (memfile.c's camera_arrive). False when the target actor can't be found. */
bool memfile_camera_arrive(void);
void memfile_void_probe_clear(void);

/* A snapshot straight to a .szm file, for the snapshot ring (memring.h): the same capture a slot would hold, the
 * slots left alone, freed once the file is written. capture_ready is the same test without a message on the screen
 * (the ring asks it every frame). */
bool        memfile_capture_ready(void);
/* why not (a message for the log: "memfile is busy", "can't save a memfile during a cutscene"...), or 0 */
const char *memfile_capture_blocked(void);
bool        memfile_capture_to(const char *path);
bool        memfile_load(int s); /* true when the load started */
void        memfile_frame(void); /* frame hook (after age_frame) */
void        memfile_binds_frame(bool menu_open); /* the memfile commands (binds.h), before memfile_frame */
bool        memfile_busy(void);
bool        memfile_loading(void); /* true while a memfile load (fast or full) is in progress */
void        memfile_slot_text(int s, char *buf, int len); /* for the memfiles menu */
const char *memfile_status(void);                         /* current save/load line, or "" */

/* sharing memfiles as .szm files in sloperinaGZ/memfiles and folders made in it (only when asked: nothing is
 * written on its own). One folder is looked at at a time: exports go into it, imports come from it. */
bool        memfile_used(int s);
const char *memfile_slot_map(int s);                      /* the slot's map (the export's first name), or "" */
bool        memfile_export(int s, const char *name);      /* write slot s as <name>.szm in the folder looked at */
int         memfile_list_files(void);  /* list the folder looked at: its folders, then its .szm files; how many */
int         memfile_list_folders(void);                   /* how many of the last list's first entries are folders */
const char *memfile_file_name(int i);                     /* from the last list (a file's without .szm) */
bool        memfile_import(int i, int s);                 /* read listed file i into slot s */
/* read the .szm at `path` into slot s (a file from a folder the caller knows) */
bool        memfile_import_at(const char *path, int s);
/* load the .szm at `path` as it is: the snapshot ring's (memring.h) own, which uses no memfile slot of the user's
 * (a private one of its own is the load's source). True when the load started. */
bool        memfile_load_file(const char *path);
bool        memfile_delete_file(int i);                   /* delete listed file i from the SD card; lists again */
const char *memfile_browsing(void);  /* the folder looked at, in sloperinaGZ/memfiles ("a/b"; "": that folder) */
bool        memfile_browse_into(int i);                   /* into folder i of the last list */
void        memfile_browse_up(void);                      /* stops at sloperinaGZ/memfiles */
void        memfile_browse_top(void);
bool        memfile_make_folder(const char *name);        /* a folder in the one looked at */
bool        memfile_delete_folder(void); /* the one looked at and all in it (not the top); then up a folder */

#endif
