#ifndef COMMAND_PARSER_H
#define COMMAND_PARSER_H

#include <stdint.h>
#include <stdbool.h>

// Maximum number of command parts (command + arguments)
#define MAX_CMD_PARTS 16

// Command parsing result
typedef struct {
    char *parts[MAX_CMD_PARTS];      // uppercased tokens (dispatch keys)
    char *raw_parts[MAX_CMD_PARTS];  // same tokens, ORIGINAL case — use for
                                     // case-sensitive arguments (e.g. the
                                     // SET NAME alias)
    uint8_t count;
} cmd_parts_t;

// Initialize the command parser
void command_parser_init(void);

// Parse a command string into parts
bool command_parser_parse(const char *cmd, cmd_parts_t *parts);

// Match abbreviated command against candidates
// Returns matched string, or NULL if ambiguous
const char* command_parser_match(const char *abbrev, const char **candidates, uint8_t count);

// Execute a parsed command
void command_parser_execute(cmd_parts_t *parts);

// Firmware version string, e.g. "Raiden Pico Glitcher v0.27" (VERSION command +
// boot banner share this).
const char *command_parser_version(void);

// Seed the live subsystems (glitch engine + crowbar bench declaration) from the
// persistent board_config() store. Call once at boot, AFTER glitch_init() and
// target_init() have set their own hard-coded defaults.
void command_parser_apply_saved_config(void);

#endif // COMMAND_PARSER_H
