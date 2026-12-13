//  Description:
//
//		fake_ssh.c -- stands in for ssh in tests/smoke5.sh.
//
//		Built as build/fakessh/ssh.exe, so wtmux sees a program named ssh
//		running in a pane's shell, without any network or real login: it
//		prints a marker with its arguments and then waits, as a login session
//		would, until it is ended (or after ten minutes).
//

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include <stdio.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Print "FAKESSH-CONNECTED <args>" and wait.
  *
  * @param  argc The argument count.
  * @param  argv The arguments, echoed.
  *
  * @retval 0 after the wait.
  */
int main( int argc, char **argv )
{
	int i;

	printf( "FAKESSH-CONNECTED" );
	for ( i = 1; i < argc; i++ )
	{
		printf( " %s", argv[i] );
	}
	printf( "\n" );
	fflush( stdout );
	Sleep( 600000 );
	return 0;
}
