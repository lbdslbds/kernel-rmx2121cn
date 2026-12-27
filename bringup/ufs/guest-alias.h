// SPDX-License-Identifier: MIT
// Only used in the disposable QEMU guest. Keep the GPT and ACK labels intact.
struct alias_rule {
    const char *raw, *alias;
};

/* Based on the public realme Android S block/partitions/efi.c table.
 * Require exact matches. Never truncate a longer, unrelated label.
 */
static const struct alias_rule lab_aliases[] = {
    { "opporeserve1", "oplusreserve1" }, { "opporeserve2", "oplusreserve2" },
    { "opporeserve3", "oplusreserve3" }, { "opporeserve4", "oplusreserve4" },
    { "opporeserve5", "oplusreserve5" }, { "opporeserve6", "oplusreserve6" },
    { "oppo_custom", "oplus_custom" }
};

static const char *alias_for(const char *name)
{
    for (unsigned i = 0; i < sizeof(lab_aliases)/sizeof(*lab_aliases); i++)
        if (!strcmp(name,lab_aliases[i].raw))
            return lab_aliases[i].alias;
    return NULL;
}

static int check_names(const struct unit *unit)
{
    for (unsigned i = 0; i < unit->parts; i++) {
        const char *label = unit->part[i].label;
        const char *alias = alias_for(label);
        size_t n = strspn(label, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-");
        if (!n || label[n]) return 0;
        for (unsigned j = 0; j < unit->parts; j++) {
            const char *other = unit->part[j].label;
            if (i != j && (!strcmp(label,other) || (alias && !strcmp(alias,other)))) return 0;
        }
    }
    return 1;
}

static void link_verified(const char *label, const char *target)
{
    char name[128];
    struct stat real, linked;
    CHECK(snprintf(name,sizeof(name),"/dev/block/by-name/%s",label) < (int)sizeof(name));
    CHECK(!stat(target,&real) && S_ISBLK(real.st_mode));
    CHECK(!symlink(target,name));
    CHECK(!stat(name,&linked) && S_ISBLK(linked.st_mode) && linked.st_rdev == real.st_rdev);
}

static void verify_aliases(const struct unit *unit, char disk)
{
    const struct unit collision = {.parts=2, .part={{.label="opporeserve2"},{.label="oplusreserve2"}}};
    const struct unit duplicate = {.parts=2, .part={{.label="super"},{.label="super"}}};
    const struct unit invalid = {.parts=1, .part={{.label="../boot"}}};
    CHECK(!check_names(&collision) && !check_names(&duplicate) && !check_names(&invalid));
    CHECK(!alias_for("opporeserve10") && !alias_for("oppo_custom_alt"));
    CHECK(unit->parts == 64 && check_names(unit));
    // All labels, LUN, partition indices, extents, read-only state and hashes
    // have already been matched against the actual guest devices.
    CHECK(!mkdir("/dev/block",0755));
    CHECK(!mkdir("/dev/block/by-name",0755));
    unsigned aliases = 0;
    for (unsigned i=0; i<unit->parts; i++) {
        char target[48];
        const struct part *p=&unit->part[i];
        const char *alias=alias_for(p->label);
        snprintf(target,sizeof(target),"/dev/sd%c%u",disk,p->number);
        link_verified(p->label,target);
        if (alias) {
            link_verified(alias,target);
            dprintf(1,"RMX_ALIAS %s %s sd%c%u\n",p->label,alias,disk,p->number);
            aliases++;
        }
    }
    CHECK(aliases == 7);
    dprintf(1,"RMX_NAMES_OK raw=64 aliases=7 rejected=3 exact=1\n");
}
