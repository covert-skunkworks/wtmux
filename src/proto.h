//  Description:
//
//		proto.h -- the client / server protocol over the named pipe.
//
//		The pipe is \\.\pipe\wtmux-<user>-<socket>, byte mode, duplex.  Every
//		message is an 8-byte header followed by its payload; integers are
//		little-endian (both ends are the same executable, so the struct
//		layouts are simply shared):
//
//		  off size field
//		  0     4  type  (PROTO_*)
//		  4     4  len   payload bytes that follow
//
//		A client connects, sends IDENTIFY and then COMMAND with its argv.
//		The server runs the command, sending PRINT / ERROR text, and then
//		either EXIT (one-shot commands such as list-sessions) or ATTACH
//		(new-session, attach-session), after which the client forwards
//		console INPUT and RESIZE and writes OUTPUT to its console until it
//		gets EXIT.
//

#ifndef PROTO_H
#define PROTO_H

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include <stdint.h>

//------------------------------------------------------------------------------
//------------------------------- Macros and constants -------------------------
//------------------------------------------------------------------------------

#define PROTO_VERSION      1
#define PROTO_MAX_PAYLOAD  ( 16u * 1024u * 1024u )

// client -> server
#define PROTO_IDENTIFY     1   // proto_identify, then the cwd as UTF-8 (NUL-terminated)
#define PROTO_COMMAND      2   // argv as consecutive NUL-terminated UTF-8 strings
#define PROTO_INPUT        3   // array of proto_event
#define PROTO_RESIZE       4   // int32 cols, int32 rows
#define PROTO_CLOSING      5   // the console window's close button was clicked (no payload)

// server -> client
#define PROTO_OUTPUT       10  // bytes for the console (UTF-8 with VT sequences)
#define PROTO_PRINT        11  // text for stdout
#define PROTO_ERROR        12  // text for stderr
#define PROTO_ATTACH       13  // enter interactive mode
#define PROTO_EXIT         14  // int32 exit code, then a message (may be empty)

// internal to the server: the connection was lost
#define PROTO_GONE         100

// proto_identify.flags
#define PROTO_IDF_TTY      0x01  // the client has a console it can draw on

// proto_event.type
#define PROTO_EV_KEY       1
#define PROTO_EV_MOUSE     2
#define PROTO_EV_FOCUS     3

//------------------------------------------------------------------------------
//------------------------------- Types and structures -------------------------
//------------------------------------------------------------------------------

/** Message header. */
typedef struct
{
	uint32_t type;
	uint32_t len;
} proto_header;

/** IDENTIFY payload (followed by the cwd string). */
typedef struct
{
	uint32_t version;
	int32_t  cols, rows;
	uint32_t flags;    // PROTO_IDF_*
	int32_t  pane_id;  // from WTMUX_PANE, -1 if not inside a pane
} proto_identify;

/** One console input event, a compact copy of INPUT_RECORD. */
typedef struct
{
	uint16_t type;     // PROTO_EV_*
	uint16_t vk;       // key: wVirtualKeyCode
	uint16_t scan;     // key: wVirtualScanCode
	uint16_t ch;       // key: UTF-16 unit
	uint32_t state;    // dwControlKeyState
	uint16_t down;     // key: bKeyDown; focus: 1 gained, 0 lost
	uint16_t repeat;   // key: wRepeatCount
	int16_t  x, y;     // mouse: position relative to the window
	uint32_t buttons;  // mouse: dwButtonState (wheel delta in the high word)
	uint32_t flags;    // mouse: dwEventFlags
} proto_event;

#endif  // PROTO_H
