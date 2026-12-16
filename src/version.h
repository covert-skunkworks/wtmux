//  Description:
//
//		version.h -- the program version, in one place.
//
//		A header of its own because the resource compiler reads it too:
//		res/wtmux.rc puts the version into the exe (Explorer shows it under
//		Properties > Details), and windres cannot parse the C declarations
//		in wtmux.h.
//
//		The numbers and the string must agree; a release tag v<major>.<minor>
//		must match the string (the GitHub build checks it).
//

#ifndef VERSION_H
#define VERSION_H

//------------------------------------------------------------------------------
//------------------------------- Macros and constants -------------------------
//------------------------------------------------------------------------------

#define WT_VERSION_MAJOR  1
#define WT_VERSION_MINOR  2
#define WT_VERSION        "1.2"

#endif
