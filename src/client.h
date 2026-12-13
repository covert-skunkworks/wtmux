//  Description:
//
//		client.h -- the wtmux command-line client.
//
//		Every invocation of wtmux.exe except the server itself is a client:
//		it connects to the server's pipe (starting the server if the command
//		allows), sends its command, prints what comes back and, for
//		new-session / attach-session, turns into the interactive terminal
//		front end.
//

#ifndef CLIENT_H
#define CLIENT_H

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Run a client.
  * @param  socket Socket name (-L), NULL for "default".
  * @param  config Config file for a server this client starts, may be NULL.
  * @param  argc Number of command words (0 = new-session).
  * @param  argv Command words, UTF-8.
  * @retval Process exit code.
  */
int cli_main( const char *socket, const char *config, int argc, char **argv );

#endif  // CLIENT_H
