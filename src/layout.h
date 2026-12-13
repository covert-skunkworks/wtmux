//  Description:
//
//		layout.h -- the tree that divides a window into panes.
//
//		This is tmux's layout model.  A window's area is a tree of cells: a
//		leaf holds one pane, an inner cell lays its children out either side
//		by side (LAY_LEFTRIGHT) or stacked (LAY_TOPBOTTOM).  Neighbouring
//		children are separated by a one-cell border, so for a LEFTRIGHT cell
//
//		  sum( child.sx ) + ( nkids - 1 ) == parent.sx
//		  child.sy == parent.sy                       for every child
//
//		and the TOPBOTTOM case is the same with x and y swapped.  An inner
//		cell always has at least two children; removing a pane collapses a
//		cell left with one.
//
//		Layout strings use tmux's format so saved layouts are interchangeable
//		with tmux's select-layout:
//
//		  csum,WxH,X,Y,ID                leaf
//		  csum,WxH,X,Y{child,child...}   LEFTRIGHT
//		  csum,WxH,X,Y[child,child...]   TOPBOTTOM
//
//		where csum is a 16-bit checksum of the rest, printed as 4 hex digits:
//		  csum = 0; for each byte c: csum = ( csum >> 1 ) + ( ( csum & 1 ) << 15 ); csum += c;
//		Only the outermost cell carries the checksum.
//

#ifndef LAYOUT_H
#define LAYOUT_H

//------------------------------------------------------------------------------
//------------------------------- Includes -------------------------------------
//------------------------------------------------------------------------------

#include <stddef.h>

//------------------------------------------------------------------------------
//------------------------------- Macros and constants -------------------------
//------------------------------------------------------------------------------

// Directions for lay_resize_pane().
#define LAY_DIR_LEFT   0
#define LAY_DIR_RIGHT  1
#define LAY_DIR_UP     2
#define LAY_DIR_DOWN   3

// Presets for lay_preset(), in the order next-layout cycles through them.
#define LAY_EVEN_HORIZONTAL  0
#define LAY_EVEN_VERTICAL    1
#define LAY_MAIN_HORIZONTAL  2
#define LAY_MAIN_VERTICAL    3
#define LAY_TILED            4
#define LAY_NPRESETS         5

//------------------------------------------------------------------------------
//------------------------------- Types and structures -------------------------
//------------------------------------------------------------------------------

typedef enum
{
	LAY_PANE = 0,    // leaf
	LAY_LEFTRIGHT,   // children side by side
	LAY_TOPBOTTOM    // children stacked
} lay_type;

/** A node of the layout tree. */
typedef struct lay_cell
{
	lay_type          type;
	struct lay_cell  *parent;
	struct lay_cell **kids;    // inner cells only
	int               nkids;
	int               sx, sy;  // size in cells
	int               xoff, yoff;  // position within the window
	void             *pane;    // leaf only: the owner's pane object
} lay_cell;

/** Callback returning the numeric id written for a pane in a layout string. */
typedef int ( *lay_pane_id_fn )( const void *pane );

//------------------------------------------------------------------------------
//------------------------------- Public API -----------------------------------
//------------------------------------------------------------------------------

/**
  * @brief  Create a single-leaf tree covering a whole window.
  * @param  pane Owner's pane for the leaf.
  * @param  sx Width.
  * @param  sy Height.
  * @retval New root leaf at offset 0,0.
  */
lay_cell *lay_new_root( void *pane, int sx, int sy );

/**
  * @brief  Free a tree recursively (the panes themselves are not touched).
  * @param  c Root of the subtree, may be NULL.
  * @retval None.
  */
void lay_free( lay_cell *c );

/**
  * @brief  Split a leaf, creating a new leaf for new_pane beside it.
  *
  * LAY_LEFTRIGHT puts the new pane to the right (to the left if before is
  * set); LAY_TOPBOTTOM puts it below (above if before).  If the leaf's parent
  * already has the requested type the new leaf becomes a sibling, otherwise
  * the leaf is replaced by a new inner cell holding both.  The space comes
  * only from the split leaf.
  *
  * @param  root Root pointer of the tree (may change when the root is split).
  * @param  leaf Leaf to split.
  * @param  type LAY_LEFTRIGHT or LAY_TOPBOTTOM.
  * @param  size Cells for the new pane, or -1 for half.  Clamped so both
  *         panes keep at least one cell.
  * @param  before Non-zero to place the new pane left of / above the leaf.
  * @param  new_pane Owner's pane for the new leaf.
  * @param  out Receives the new leaf, may be NULL.
  * @retval 0 on success, -1 if the leaf is too small (needs 3 cells).
  */
int lay_split( lay_cell **root, lay_cell *leaf, lay_type type, int size,
               int before, void *new_pane, lay_cell **out );

/**
  * @brief  Remove a leaf, giving its space to a neighbour, and free it.
  *
  * The space goes to the previous sibling, or the next one if the leaf was
  * first.  An inner cell left with one child is replaced by that child.
  * Removing the last leaf frees the tree and sets *root to NULL.
  *
  * @param  root Root pointer of the tree.
  * @param  leaf Leaf to remove.
  * @retval None.
  */
void lay_remove( lay_cell **root, lay_cell *leaf );

/**
  * @brief  Resize a whole tree to a new window size.
  *
  * Space is distributed proportionally to the children's current sizes,
  * every cell keeping at least one column / row.  If the window is too small
  * to give every pane a cell, the tree keeps its minimum size and simply
  * overflows the window (the renderer clips it).
  *
  * @param  root Tree root.
  * @param  sx New width.
  * @param  sy New height.
  * @retval None.
  */
void lay_resize_root( lay_cell *root, int sx, int sy );

/**
  * @brief  Recompute xoff / yoff for a subtree from its own offset and sizes.
  * @param  c Subtree root.
  * @retval None.
  */
void lay_fix_offsets( lay_cell *c );

/**
  * @brief  Move one of a pane's borders, like tmux resize-pane -L/-R/-U/-D.
  *
  * The border moves in the given direction by up to amount cells.  For
  * LAY_DIR_RIGHT the pane's right border moves right (the pane grows) if it
  * has a neighbour on the right; otherwise its left border moves right (it
  * shrinks).  The other directions are analogous.  Space is taken from the
  * cells on the far side of the border, nearest first, never shrinking any
  * cell below one column / row.
  *
  * @param  leaf Pane's leaf.
  * @param  dir LAY_DIR_*.
  * @param  amount Cells to move.
  * @retval Number of cells actually moved (0 if nothing could move).
  */
int lay_resize_pane( lay_cell *leaf, int dir, int amount );

/**
  * @brief  Grow or shrink a cell's trailing edge (right edge for a child of
  *         a LEFTRIGHT cell, bottom edge for TOPBOTTOM) by delta cells.
  *
  * Positive delta grows the cell and shrinks the following siblings; negative
  * delta shrinks it and grows the next sibling.  Used for mouse border drags.
  *
  * @param  cell Cell whose trailing edge moves; must not be its parent's last child.
  * @param  delta Signed number of cells.
  * @retval Number of cells actually moved, signed.
  */
int lay_move_edge( lay_cell *cell, int delta );

/**
  * @brief  Find the cell whose trailing edge (border) lies at x,y.
  * @param  root Tree root.
  * @param  x Column in window coordinates.
  * @param  y Row in window coordinates.
  * @retval The cell for lay_move_edge(), or NULL if x,y is not on a border.
  */
lay_cell *lay_edge_at( lay_cell *root, int x, int y );

/**
  * @brief  Find the leaf containing the pane.
  * @param  root Tree root.
  * @param  pane Pane to look for.
  * @retval Leaf, or NULL if not in the tree.
  */
lay_cell *lay_find_pane( lay_cell *root, const void *pane );

/**
  * @brief  Find the leaf whose area contains x,y (borders excluded).
  * @param  root Tree root.
  * @param  x Column.
  * @param  y Row.
  * @retval Leaf, or NULL.
  */
lay_cell *lay_leaf_at( lay_cell *root, int x, int y );

/**
  * @brief  Count leaves.
  * @param  root Tree root, may be NULL.
  * @retval Number of leaves.
  */
int lay_count( const lay_cell *root );

/**
  * @brief  List leaves in tree order (depth first, left/top child first).
  * @param  root Tree root.
  * @param  out Receives up to max leaves.
  * @param  max Capacity of out.
  * @retval Number of leaves stored.
  */
int lay_leaves( lay_cell *root, lay_cell **out, int max );

/**
  * @brief  Build a preset layout for a list of panes.
  *
  * even-horizontal: all panes side by side, equal widths.
  * even-vertical:   all panes stacked, equal heights.
  * main-horizontal: panes[0] on top with height main_h (clamped), the rest
  *                  side by side below it.
  * main-vertical:   panes[0] on the left with width main_w (clamped), the
  *                  rest stacked on the right.
  * tiled:           a grid as square as possible; rows are TOPBOTTOM
  *                  children, each a LEFTRIGHT row (a row with one pane is a
  *                  plain leaf); the last row may hold fewer panes.
  * Space that does not divide evenly goes to the last cells.
  *
  * @param  preset LAY_EVEN_HORIZONTAL .. LAY_TILED.
  * @param  panes Panes in order.
  * @param  npanes Number of panes (>= 1).
  * @param  sx Window width.
  * @param  sy Window height.
  * @param  main_w main-pane-width option.
  * @param  main_h main-pane-height option.
  * @retval New tree root with offsets fixed.
  */
lay_cell *lay_preset( int preset, void **panes, int npanes, int sx, int sy,
                      int main_w, int main_h );

/**
  * @brief  Make the children of the leaf's parent equal in size
  *         (select-layout -E).
  * @param  leaf Any leaf; its parent's children are evened out.
  * @retval None.
  */
void lay_spread( lay_cell *leaf );

/**
  * @brief  Write a tree as a tmux layout string with checksum.
  * @param  root Tree root.
  * @param  id Callback giving each pane's id.
  * @param  out Output buffer.
  * @param  size Size of out.
  * @retval 0 on success, -1 if out is too small.
  */
int lay_dump( const lay_cell *root, lay_pane_id_fn id, char *out, size_t size );

/**
  * @brief  Parse a tmux layout string into a new tree.
  *
  * Leaves receive panes[0..npanes-1] in tree order; pane ids in the string
  * are ignored.  The checksum is verified.  The result has the size given in
  * the string; call lay_resize_root() to fit it to the window.
  *
  * @param  s Layout string.
  * @param  panes Panes to assign.
  * @param  npanes Number of panes; must equal the number of leaves.
  * @param  out Receives the new root.
  * @retval 0 on success, -1 syntax error, -2 bad checksum, -3 pane count mismatch,
  *         -4 sizes inconsistent.
  */
int lay_parse( const char *s, void **panes, int npanes, lay_cell **out );

#endif  // LAYOUT_H
