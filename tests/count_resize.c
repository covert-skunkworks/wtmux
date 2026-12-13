//  Description:
//
//		count_resize.c -- count the resizes a pane's program is given, for
//		tests/smoke4.sh.
//
//		Runs in a pane, reads its console input for a while and counts the
//		WINDOW_BUFFER_SIZE_EVENT records the pseudo console delivers: one for
//		every size wtmux gives it.  Each is a resize signal for the program
//		(SIGWINCH under MSYS2), so dragging a border must not produce one per
//		column the mouse crosses.  Prints the count and the final size:
//
//		  count_resize SECONDS
//		  RESIZES 3 SIZE 42x14
//

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

int main( int argc, char **argv )
{
	CONSOLE_SCREEN_BUFFER_INFO csbi;
	INPUT_RECORD rec[64];
	HANDLE in = GetStdHandle( STD_INPUT_HANDLE );
	HANDLE out = GetStdHandle( STD_OUTPUT_HANDLE );
	DWORD mode, n, i;
	ULONGLONG end;
	int resizes = 0;

	end = GetTickCount64() + (ULONGLONG)( argc > 1 ? atoi( argv[1] ) : 10 ) * 1000;
	if ( GetConsoleMode( in, &mode ) )
	{
		SetConsoleMode( in, ( mode | ENABLE_WINDOW_INPUT ) & ~(DWORD)ENABLE_QUICK_EDIT_MODE );
	}
	printf( "COUNTING\n" );
	fflush( stdout );
	while ( GetTickCount64() < end )
	{
		if ( WaitForSingleObject( in, 100 ) != WAIT_OBJECT_0 )
		{
			continue;
		}
		if ( !ReadConsoleInputW( in, rec, (DWORD)( sizeof rec / sizeof rec[0] ), &n ) )
		{
			break;
		}
		for ( i = 0; i < n; i++ )
		{
			if ( rec[i].EventType == WINDOW_BUFFER_SIZE_EVENT )
			{
				resizes++;
			}
		}
	}
	if ( !GetConsoleScreenBufferInfo( out, &csbi ) )
	{
		memset( &csbi, 0, sizeof csbi );
	}
	printf( "RESIZES %d SIZE %dx%d\n", resizes, csbi.srWindow.Right - csbi.srWindow.Left + 1,
	        csbi.srWindow.Bottom - csbi.srWindow.Top + 1 );
	return 0;
}
