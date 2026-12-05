/* The data-only CODE segment of ezdyn: a constant table and zeroed
 * storage, linked at its CODE zone's base, no code. */

const unsigned char dyn_tab[4] = { 1, 2, 3, 4 };
unsigned char dyn_buf[256];
