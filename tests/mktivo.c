/* Builds a tiny synthetic .TiVo program stream with the same cipher, to check the decrypt round trip. */
#include "../src/tt_decrypt.c"

int main(int argc, char **argv)
{
    (void)argc;
    const char *mak = "1234567890";
    FILE *f = fopen(argv[1], "wb"), *plain = fopen(argv[2], "wb");
    const char xml[] = "<?xml version=\"1.0\"?><x>synthetic</x>";
    uint8_t h[16] = {'T', 'i', 'V', 'o', 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1};
    uint32_t chunk = 12 + sizeof xml, off = 16 + chunk;
    h[10] = (uint8_t)(off >> 24);
    h[11] = (uint8_t)(off >> 16);
    h[12] = (uint8_t)(off >> 8);
    h[13] = (uint8_t)off; /* PS: flags 0 */
    h[6] = 0;
    h[7] = 1;
    fwrite(h, 1, 16, f);
    uint8_t ch[12] = {0};
    put32(chunk, ch);
    put32(sizeof xml, ch + 4);
    fwrite(ch, 1, 12, f);
    fwrite(xml, 1, sizeof xml, f);

    tstate st;
    memset(&st, 0, sizeof st);
    st_setup_key(&st, (const uint8_t *)xml, sizeof xml, (const uint8_t *)mak, strlen(mak));
    st_prepare(&st, 0xE0, 0);
    uint8_t crypted[4] = {1, 2, 3, 4};
    ts_decrypt(st.active, crypted, 4);

    uint8_t pay[600];
    memset(pay, 0x55, sizeof pay);
    for (int i = 0; i < 20; i++) {
        pay[i * 20] = 0;
        pay[i * 20 + 1] = 0;
        pay[i * 20 + 2] = 1;
        pay[i * 20 + 3] = 1;
    }
    uint8_t priv[16] = {0x80, 0x40, 0, 0x20, 0x10, 0, 0, 0, 0, 0, 0, 0, 0, 0x02, 0, 0x01};
    uint16_t len = (uint16_t)(2 + 3 + 17 + sizeof pay - 2 - 2 + 2);
    /* PES: code, len(2), 0xB0 (scrambled), 0x01 (ext flag), hdrlen 17, ext flags 0x80, 16 private bytes, payload */
    uint8_t hdr[] = {0x00, 0x00, 0xB0, 0x01, 17, 0x80};
    uint16_t plen = (uint16_t)(sizeof hdr - 2 + 16 + sizeof pay);
    (void)len;
    hdr[0] = (uint8_t)(plen >> 8);
    hdr[1] = (uint8_t)plen;
    uint8_t enc[600];
    memcpy(enc, pay, sizeof pay);
    ts_decrypt(st.active, enc, sizeof enc);
    uint8_t sc[4] = {0, 0, 1, 0xBA};
    fwrite(sc, 1, 4, f);
    fwrite(sc, 1, 4, plain);
    {
        uint8_t z[10] = {0x44};
        fwrite(z, 1, 10, f);
        fwrite(z, 1, 10, plain);
    }
    fwrite(sc, 1, 3, f);
    fwrite(sc, 1, 3, plain);
    fputc(0xE0, f);
    fwrite(hdr, 1, sizeof hdr, f);
    fwrite(priv, 1, 16, f);
    fwrite(enc, 1, sizeof enc, f);
    uint8_t phdr[] = {0x00, 0x00, 0x80, 0x01, 17, 0x80};
    phdr[0] = hdr[0];
    phdr[1] = hdr[1];
    fputc(0xE0, plain);
    fwrite(phdr, 1, sizeof phdr, plain);
    fwrite(priv, 1, 16, plain);
    fwrite(pay, 1, sizeof pay, plain);
    uint8_t end[4] = {0, 0, 1, 0xB9};
    fwrite(end, 1, 4, f);
    fwrite(end, 1, 4, plain);
    fclose(f);
    fclose(plain);
    return 0;
}
