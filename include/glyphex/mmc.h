/*
 * GlyphexOS - i.MX uSDHC host controller and SD/SDIO card protocol.
 */
#ifndef GLYPHEX_MMC_H
#define GLYPHEX_MMC_H

#include <stdint.h>
#include <stdbool.h>
#include <glyphex/kernel.h>

/* Response types */
#define MMC_RSP_NONE  0
#define MMC_RSP_R1    1      /* 48 bit, CRC + index check (also R5, R6, R7) */
#define MMC_RSP_R1B   2      /* R1 with busy */
#define MMC_RSP_R2    3      /* 136 bit (CID/CSD) */
#define MMC_RSP_R3    4      /* 48 bit, no CRC/index (OCR; also R4) */

struct mmc_cmd {
    uint8_t  opcode;
    uint32_t arg;
    uint8_t  rsp;
    uint32_t resp[4];        /* resp[0] = bits 127..96 for R2, else the 32-bit response */
};

struct mmc_data {
    void    *buf;
    uint32_t blksz;
    uint32_t blocks;
    bool     write;
};

struct usdhc {
    const char *name;
    uintptr_t   base;
    int         index;       /* 1..3 */
    uint32_t    base_hz;     /* controller input clock */
    uint32_t    clock_hz;    /* current card clock */
    int         bus_width;
    kmutex_t    lock;
    /* statistics */
    uint32_t    n_cmds, n_errors, n_timeouts;
    char        last_err[48];  /* last failure, for the status screen */
    uint64_t    bytes_read, bytes_written;
};

int  usdhc_init(struct usdhc *h, const char *name, uintptr_t base, int index);
int  usdhc_attach(struct usdhc *h, const char *name, uintptr_t base, int index);
bool usdhc_dat0_high(struct usdhc *h);
int  usdhc_set_clock(struct usdhc *h, uint32_t hz);
void usdhc_set_bus_width(struct usdhc *h, int width);
int  usdhc_cmd(struct usdhc *h, struct mmc_cmd *cmd, struct mmc_data *data);
void usdhc_reset_lines(struct usdhc *h);
void usdhc_log_regs(struct usdhc *h);

/* SD memory card */
struct sd_card {
    struct usdhc *host;
    bool     present;
    bool     high_capacity;  /* block addressed */
    bool     inherited;      /* using the boot loader's setup (RCA unknown) */
    uint32_t rca;
    uint32_t ocr;
    uint32_t cid[4], csd[4];
    uint64_t sectors;
    char     product[6];
    uint8_t  manufacturer;
    uint16_t oem;
    uint32_t serial;
    uint8_t  rev_major, rev_minor;
    uint16_t mfg_year;
    uint8_t  mfg_month;
};

int sd_init(struct sd_card *card, struct usdhc *host, uint32_t max_hz, int max_width);
int sd_attach_inherited(struct sd_card *card, struct usdhc *host);
int sd_read(struct sd_card *card, uint64_t lba, uint32_t count, void *buf);
int sd_write(struct sd_card *card, uint64_t lba, uint32_t count, const void *buf);

/* SDIO probe (Wi-Fi) */
struct sdio_info {
    uint32_t ocr;
    uint32_t rca;
    uint8_t  cccr_rev, sdio_rev, num_funcs;
    uint16_t vendor, device;
};
int sdio_probe(struct usdhc *host, struct sdio_info *info);

#endif
