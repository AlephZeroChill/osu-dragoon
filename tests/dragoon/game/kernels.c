// Dragoon's small programs (crates/dragoon-testing/kernels), with the memory functions they bring under other names.
#define memcpy kernel_memcpy
#define memset kernel_memset
#define kernels kernel_table
#define FLOATS
#include KERNELS
