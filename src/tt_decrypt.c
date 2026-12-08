/* .TiVo (MAK-encrypted) to .ty decryption entry point. */
#include "tt.h"
#include <stdio.h>
int tt_decrypt_main(int argc, char **argv)
{
    (void)argc; (void)argv;
    fprintf(stderr, "tivotool: .TiVo decryption (Turing stream cipher, MAK) is not implemented in this build yet.\n");
    return 1;
}
