/* SPDX-License-Identifier: BSD-2-Clause */
#define _GNU_SOURCE

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <linux/fs.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#define USB_CONFIG "configs/c.1"
#define TCM_FUNCTION "functions/tcm.target"
#define TCM_HBA "/sys/kernel/config/target/core/iblock_0"
#define TCM_FABRIC "/sys/kernel/config/target/usb_gadget"
#define TCM_NAA "naa.1234567890"
#define TCM_PORT TCM_FABRIC "/" TCM_NAA
#define TCM_TPG TCM_PORT "/tpgt_1"
#define TCM_CONFIG_LINK USB_CONFIG "/target"

struct disk {
    char name[NAME_MAX + 1];
    int tcm_lun;
};

struct attribute {
    const char *name;
    const char *value;
};

static _Noreturn void hold(void)
{
    for (;;) {
        sleep(60);
    }
}

static _Noreturn void fail(const char *message)
{
    fprintf(stderr, "Mass Storage: %s\n", message);
    hold();
}

static bool set_attr(const char *path, const char *value)
{
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) {
        perror(path);
        return false;
    }
    size_t size = strlen(value);
    ssize_t written = write(fd, value, size);
    if (written < 0) {
        perror(path);
    } else if ((size_t)written != size) {
        fprintf(stderr, "Mass Storage: short write to %s\n", path);
    }
    if (close(fd) < 0) {
        perror(path);
        return false;
    }
    return written >= 0 && (size_t)written == size;
}

static void write_attr(const char *path, const char *value)
{
    if (!set_attr(path, value)) {
        fail("cannot set gadget attribute");
    }
}

static bool set_attrs(const char *directory, const struct attribute *attrs)
{
    for (; attrs->name; attrs++) {
        char path[PATH_MAX];
        snprintf(path, sizeof(path), "%s/%s", directory, attrs->name);
        if (!set_attr(path, attrs->value)) {
            return false;
        }
    }
    return true;
}

static void make_dir(const char *path)
{
    if (mkdir(path, 0755) < 0) {
        perror(path);
        fail("cannot create gadget directory");
    }
}

static void remove_dir(const char *path)
{
    if (rmdir(path) < 0) {
        perror(path);
        fail("cannot remove the incomplete USB storage configuration");
    }
}

static void remove_link(const char *path)
{
    if (unlink(path) < 0) {
        perror(path);
        fail("cannot remove a USB storage link");
    }
}

static int whole_disk(const struct dirent *entry)
{
    const char *name = entry->d_name;
    return entry->d_type == DT_LNK && name[0] != '.' &&
           strncmp(name, "md", 2) != 0 && strncmp(name, "dm-", 3) != 0 &&
           strncmp(name, "ram", 3) != 0 && strncmp(name, "zram", 4) != 0;
}

static bool prepare_disk(const char *name)
{
    char path[PATH_MAX];
    unsigned int major_number, minor_number;
    uint64_t size;
    int read_only;

    snprintf(path, sizeof(path), "/sys/block/%s/dev", name);
    FILE *attr = fopen(path, "r");
    if (!attr) {
        return false;
    }
    int parsed = fscanf(attr, "%u:%u", &major_number, &minor_number);
    fclose(attr);
    if (parsed != 2) {
        return false;
    }

    snprintf(path, sizeof(path), "/dev/%s", name);
    if (mknod(path, S_IFBLK | 0600, makedev(major_number, minor_number)) < 0 && errno != EEXIST) {
        perror(path);
        return false;
    }
    int fd = open(path, O_RDWR | O_EXCL | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    bool usable = ioctl(fd, BLKGETSIZE64, &size) == 0 && size != 0 &&
                  ioctl(fd, BLKROGET, &read_only) == 0 && read_only == 0;
    close(fd);
    return usable;
}

/* As in Linux Simple Mass Storage, scan whole disks, not their partitions. */
static struct disk *scan_disks(size_t *count)
{
    struct dirent **entries;
    int total = scandir("/sys/block", &entries, whole_disk, alphasort);
    if (total < 0) {
        return NULL;
    }
    struct disk *disks = total ? calloc(total, sizeof(*disks)) : NULL;
    if (total && !disks) {
        fail("cannot allocate the disk list");
    }
    for (int i = 0; i < total; i++) {
        if (prepare_disk(entries[i]->d_name)) {
            strcpy(disks[*count].name, entries[i]->d_name);
            disks[*count].tcm_lun = -1;
            (*count)++;
        }
        free(entries[i]);
    }
    free(entries);
    if (!*count) {
        free(disks);
        return NULL;
    }
    return disks;
}

static bool find_udc(char name[NAME_MAX + 1])
{
    DIR *dir = opendir("/sys/class/udc");
    if (!dir) {
        return false;
    }
    struct dirent *entry;
    bool found = false;
    while ((entry = readdir(dir))) {
        char path[PATH_MAX], resolved[PATH_MAX];
        if (entry->d_name[0] == '.') {
            continue;
        }
        snprintf(path, sizeof(path), "/sys/class/udc/%s", entry->d_name);
        if (realpath(path, resolved) &&
            (strstr(resolved, "/a600000.usb/") || strstr(resolved, "/a600000.dwc3/"))) {
            if (found) {
                fail("multiple primary UDC matches");
            }
            strcpy(name, entry->d_name);
            found = true;
        }
    }
    closedir(dir);
    return found;
}

static bool add_tcm_disk(const char *name, int lun_number)
{
    char device[PATH_MAX], lun[PATH_MAX], link[PATH_MAX], control[PATH_MAX];
    const struct attribute attrs[] = {
        {"control", control},
        {"enable", "1\n"},
        {NULL, NULL},
    };
    const struct attribute identity[] = {
        {"wwn/product_id", name},
        {"wwn/vendor_id", "Qualcomm"},
        {NULL, NULL},
    };

    snprintf(device, sizeof(device), TCM_HBA "/%s", name);
    snprintf(control, sizeof(control), "udev_path=/dev/%s,readonly=0\n", name);
    snprintf(lun, sizeof(lun), TCM_TPG "/lun/lun_%d", lun_number);
    snprintf(link, sizeof(link), TCM_TPG "/lun/lun_%d/virtual_scsi_port", lun_number);
    if (mkdir(device, 0755) < 0) {
        perror(device);
        return false;
    }
    if (!set_attrs(device, attrs)) {
        goto remove_device;
    }
    // Use the upstream INQUIRY labels where the target accepts them.
    set_attrs(device, identity);
    if (mkdir(lun, 0755) < 0) {
        perror(lun);
        goto remove_device;
    }
    if (symlink(device, link) == 0) {
        return true;
    }
    perror(link);
    remove_dir(lun);
remove_device:
    remove_dir(device);
    return false;
}

/* Use the same contiguous LUN assignment as Linux Simple Mass Storage. */
static bool start_tcm(struct disk *disks, size_t count, const char *udc_value)
{
    static const char *const dirs[] = {
        TCM_FUNCTION, TCM_HBA, TCM_FABRIC, TCM_PORT, TCM_TPG,
    };
    size_t created = 0;
    int next_lun = 0;

    for (; created < sizeof(dirs) / sizeof(dirs[0]); created++) {
        if (mkdir(dirs[created], 0755) < 0) {
            perror(dirs[created]);
            goto remove_dirs;
        }
    }

    if (!set_attr(TCM_TPG "/nexus", TCM_NAA "\n")) {
        goto remove_dirs;
    }
    for (size_t i = 0; i < count; i++) {
        if (add_tcm_disk(disks[i].name, next_lun)) {
            disks[i].tcm_lun = next_lun++;
        } else {
            fprintf(stderr, "Skipping %s: could not create its TCM LUN\n", disks[i].name);
        }
    }
    if (next_lun == 0 || !set_attr(TCM_TPG "/enable", "1\n")) {
        goto remove_luns;
    }
    if (symlink(TCM_FUNCTION, TCM_CONFIG_LINK) < 0) {
        perror(TCM_CONFIG_LINK);
    } else {
        if (set_attr("UDC", udc_value)) {
            printf("Exported %d disk(s) via TCM/iblock (UAS/BOT).\n", next_lun);
            for (size_t i = 0; i < count; i++) {
                if (disks[i].tcm_lun >= 0) {
                    printf("  USB LUN %d: /dev/%s\n", disks[i].tcm_lun, disks[i].name);
                }
            }
            return true;
        }
        remove_link(TCM_CONFIG_LINK);
    }
    write_attr(TCM_TPG "/enable", "0\n");

remove_luns:
    for (size_t i = 0; i < count; i++) {
        char path[PATH_MAX];
        if (disks[i].tcm_lun < 0) {
            continue;
        }
        snprintf(path, sizeof(path), TCM_TPG "/lun/lun_%d/virtual_scsi_port", disks[i].tcm_lun);
        remove_link(path);
        snprintf(path, sizeof(path), TCM_TPG "/lun/lun_%d", disks[i].tcm_lun);
        remove_dir(path);
        snprintf(path, sizeof(path), TCM_HBA "/%s", disks[i].name);
        remove_dir(path);
    }
remove_dirs:
    // Release iblock's exclusive claim before opening the same disk via BOT.
    while (created != 0) {
        remove_dir(dirs[--created]);
    }
    return false;
}

static bool add_bot_disk(const char *name)
{
    char function[PATH_MAX], path[PATH_MAX], backing[PATH_MAX];
    unsigned int read_only;
    const struct attribute attrs[] = {
        {"lun.0/removable", "0\n"},
        {"lun.0/ro", "0\n"},
        {"lun.0/file", backing},
        {NULL, NULL},
    };

    snprintf(backing, sizeof(backing), "/dev/%s\n", name);
    snprintf(function, sizeof(function), "functions/mass_storage.%s", name);
    if (mkdir(function, 0755) < 0) {
        perror(function);
        return false;
    }
    if (!set_attrs(function, attrs)) {
        goto remove_function;
    }
    // The gadget may fall back to read-only when it opens the backing device.
    snprintf(path, sizeof(path), "functions/mass_storage.%s/lun.0/ro", name);
    FILE *attr = fopen(path, "r");
    if (!attr) {
        goto remove_function;
    }
    int parsed = fscanf(attr, "%u", &read_only);
    fclose(attr);
    if (parsed != 1 || read_only != 0) {
        goto remove_function;
    }
    snprintf(path, sizeof(path), USB_CONFIG "/%s", name);
    if (symlink(function, path) == 0) {
        return true;
    }
    perror(path);
remove_function:
    remove_dir(function);
    return false;
}

static void start_bot(const struct disk *disks, size_t count, const char *udc_value)
{
    size_t exported = 0;
    for (size_t i = 0; i < count; i++) {
        if (add_bot_disk(disks[i].name)) {
            printf("  BOT disk: /dev/%s\n", disks[i].name);
            exported++;
        } else {
            fprintf(stderr, "Skipping %s: could not create its BOT disk\n", disks[i].name);
        }
    }
    if (exported == 0) {
        fail("no disks could be exported through BOT");
    }
    write_attr("UDC", udc_value);
    printf("Exported %zu disk(s) via fixed-disk BOT.\n", exported);
}

int main(void)
{
    char udc[NAME_MAX + 1], udc_value[NAME_MAX + 2];
    struct disk *disks = NULL;
    size_t count = 0;
    bool udc_found = false;

    if (mount("tmpfs", "/dev", "tmpfs", 0, "mode=0755") == 0) {
        mknod("/dev/console", S_IFCHR | 0600, makedev(5, 1));
    }
    int console = open("/dev/console", O_RDWR | O_NOCTTY);
    if (console >= 0) {
        dup2(console, STDIN_FILENO);
        dup2(console, STDOUT_FILENO);
        dup2(console, STDERR_FILENO);
        if (console > STDERR_FILENO) {
            close(console);
        }
    }
    setvbuf(stdout, NULL, _IONBF, 0);
    puts("elish Mass Storage (external initramfs)");
    if (mount("sysfs", "/sys", "sysfs", 0, NULL) < 0 ||
        mount("configfs", "/sys/kernel/config", "configfs", 0, NULL) < 0) {
        perror("mount");
        fail("sysfs or configfs unavailable");
    }

    for (unsigned int attempt = 0; attempt < 45; attempt++) {
        udc_found = find_udc(udc);
        disks = scan_disks(&count);
        if (disks && udc_found) {
            break;
        }
        if (attempt % 10 == 0) {
            printf("Waiting (%us): %zu writable disk(s), USB controller %s\n",
                   attempt, count, udc_found ? udc : "pending");
        }
        free(disks);
        disks = NULL;
        count = 0;
        sleep(1);
    }
    if (!disks || !udc_found) {
        fail("storage or USB probe did not finish");
    }
    printf("Found %zu writable disk(s); USB device controller: %s\n", count, udc);

    if (chdir("/sys/kernel/config/usb_gadget") < 0) {
        fail("USB gadget configfs unavailable");
    }
    make_dir("elish");
    if (chdir("elish") < 0) {
        fail("cannot enter gadget directory");
    }
    // Reuse the USB IDs from Linux Simple Mass Storage.
    write_attr("idVendor", "0x05f9\n");
    write_attr("idProduct", "0x1234\n");
    make_dir("strings/0x409");
    write_attr("strings/0x409/product", "Xiaomi Pad 5 Pro UFS\n");
    make_dir(USB_CONFIG);
    snprintf(udc_value, sizeof(udc_value), "%s\n", udc);
    if (!start_tcm(disks, count, udc_value)) {
        puts("TCM setup failed, falling back to fixed-disk BOT.");
        start_bot(disks, count, udc_value);
    }
    free(disks);
    hold();
}
