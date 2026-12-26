#pragma once
#include <elf.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_STACK_DEPTH 32

struct elf_sym {
	__u64 addr, size;
	char name[96];
};

struct vma_map {
	__u64 start, end, file_off;
	char path[256];
	char short_name[48];
	int pie;
	struct elf_sym *syms;
	size_t nsyms;
};

static struct vma_map *vmas;
static size_t nvmas;
static pid_t sym_pid;

static int cmp_sym(const void *a, const void *b)
{
	__u64 x = ((const struct elf_sym *)a)->addr;
	__u64 y = ((const struct elf_sym *)b)->addr;
	return (x > y) - (x < y);
}

static void load_elf_syms(struct vma_map *m)
{
	int fd = open(m->path, O_RDONLY);
	struct stat st;

	if (fd < 0)
		return;
	if (fstat(fd, &st) || st.st_size < (off_t)sizeof(Elf64_Ehdr)) {
		close(fd);
		return;
	}
	size_t len = (size_t)st.st_size;
	const unsigned char *base = mmap(NULL, len, PROT_READ, MAP_PRIVATE, fd, 0);
	close(fd);
	if (base == MAP_FAILED)
		return;

	const Elf64_Ehdr *eh = (const Elf64_Ehdr *)base;
	if (memcmp(eh->e_ident, ELFMAG, SELFMAG) != 0 || eh->e_ident[EI_CLASS] != ELFCLASS64)
		goto unmap;
	m->pie = (eh->e_type == ET_DYN);
	if (!eh->e_shoff || eh->e_shentsize < sizeof(Elf64_Shdr) ||
	    eh->e_shoff + (size_t)eh->e_shnum * eh->e_shentsize > len)
		goto unmap;

	const Elf64_Shdr *sh = (const Elf64_Shdr *)(base + eh->e_shoff);
	size_t cap = 0;
	for (unsigned i = 0; i < eh->e_shnum; i++) {
		if ((sh[i].sh_type == SHT_SYMTAB || sh[i].sh_type == SHT_DYNSYM) &&
		    sh[i].sh_entsize >= sizeof(Elf64_Sym))
			cap += sh[i].sh_size / sh[i].sh_entsize;
	}
	if (!cap)
		goto unmap;
	m->syms = malloc(cap * sizeof(*m->syms));
	if (!m->syms)
		goto unmap;

	for (unsigned i = 0; i < eh->e_shnum; i++) {
		if ((sh[i].sh_type != SHT_SYMTAB && sh[i].sh_type != SHT_DYNSYM) ||
		    sh[i].sh_link >= eh->e_shnum || sh[i].sh_entsize < sizeof(Elf64_Sym))
			continue;
		const Elf64_Shdr *str_sh = &sh[sh[i].sh_link];
		if (sh[i].sh_offset + sh[i].sh_size > len ||
		    str_sh->sh_offset + str_sh->sh_size > len)
			continue;
		const char *strs = (const char *)(base + str_sh->sh_offset);
		size_t count = sh[i].sh_size / sh[i].sh_entsize;
		for (size_t j = 0; j < count; j++) {
			const Elf64_Sym *s = (const Elf64_Sym *)(base + sh[i].sh_offset + j * sh[i].sh_entsize);
			unsigned type = ELF64_ST_TYPE(s->st_info);
			if (!s->st_value || s->st_shndx == SHN_UNDEF ||
			    (type != STT_FUNC && type != STT_GNU_IFUNC) ||
			    s->st_name >= str_sh->sh_size)
				continue;
			const char *nm = strs + s->st_name;
			if (!*nm)
				continue;
			struct elf_sym *dst = &m->syms[m->nsyms++];
			dst->addr = s->st_value;
			dst->size = s->st_size;
			snprintf(dst->name, sizeof(dst->name), "%s", nm);
		}
	}
	if (m->nsyms)
		qsort(m->syms, m->nsyms, sizeof(*m->syms), cmp_sym);
unmap:
	munmap((void *)base, len);
}

static void refresh_vmas(pid_t pid)
{
	char maps_path[64], line[512];
	snprintf(maps_path, sizeof(maps_path), "/proc/%d/maps", (int)pid);
	FILE *f = fopen(maps_path, "r");
	if (!f)
		return;
	size_t next_n = 0, cap = 64;
	struct vma_map *next_vmas = calloc(cap, sizeof(*next_vmas));
	if (!next_vmas) {
		fclose(f);
		return;
	}
	while (fgets(line, sizeof(line), f)) {
		unsigned long long s = 0, e = 0, off = 0;
		char perms[8] = {}, path[256] = {};
		int n = sscanf(line, "%llx-%llx %7s %llx %*x:%*x %*u %255[^\n]",
			       &s, &e, perms, &off, path);
		if (n < 4 || !strchr(perms, 'x'))
			continue;
		if (next_n == cap) {
			cap *= 2;
			struct vma_map *grown = realloc(next_vmas, cap * sizeof(*next_vmas));
			if (!grown)
				break;
			next_vmas = grown;
		}
		struct vma_map *m = &next_vmas[next_n++];
		memset(m, 0, sizeof(*m));
		m->start = s;
		m->end = e;
		m->file_off = off;
		char *trimmed = path;
		while (*trimmed == ' ')
			trimmed++;
		snprintf(m->path, sizeof(m->path), "%s", trimmed);
		const char *slash = strrchr(trimmed, '/');
		snprintf(m->short_name, sizeof(m->short_name), "%.47s",
			 slash ? slash + 1 : (*trimmed ? trimmed : "anon"));
		if (*trimmed == '/') {
			int shared = 0;
			for (size_t k = 0; k + 1 < next_n; k++) {
				if (!strcmp(next_vmas[k].path, m->path) && next_vmas[k].nsyms) {
					m->pie = next_vmas[k].pie;
					m->nsyms = next_vmas[k].nsyms;
					m->syms = malloc(m->nsyms * sizeof(*m->syms));
					if (m->syms)
						memcpy(m->syms, next_vmas[k].syms, m->nsyms * sizeof(*m->syms));
					else
						m->nsyms = 0;
					shared = 1;
					break;
				}
			}
			if (!shared)
				load_elf_syms(m);
		}
	}
	fclose(f);
	if (!next_n) {
		free(next_vmas);
		return;
	}
	for (size_t i = 0; i < nvmas; i++)
		free(vmas[i].syms);
	free(vmas);
	vmas = next_vmas;
	nvmas = next_n;
	sym_pid = pid;
}

static void free_vmas(void)
{
	for (size_t i = 0; i < nvmas; i++)
		free(vmas[i].syms);
	free(vmas);
	vmas = NULL;
	nvmas = 0;
}

static void json_escaped(const char *s)
{
	putchar('"');
	for (; *s; s++) {
		if (*s == '"' || *s == '\\')
			putchar('\\');
		if ((unsigned char)*s >= 0x20)
			putchar(*s);
	}
	putchar('"');
}

static void format_ip(__u64 ip, pid_t pid, char *buf, size_t sz)
{
	if (!nvmas || sym_pid != pid)
		refresh_vmas(pid);
	for (int attempt = 0; attempt < 2; attempt++) {
		for (size_t i = 0; i < nvmas; i++) {
			struct vma_map *m = &vmas[i];
			if (ip < m->start || ip >= m->end)
				continue;
			__u64 rel = m->pie ? (ip - m->start + m->file_off) : ip;
			if (m->nsyms) {
				size_t lo = 0, hi = m->nsyms;
				while (lo < hi) {
					size_t mid = lo + (hi - lo) / 2;
					if (m->syms[mid].addr <= rel)
						lo = mid + 1;
					else
						hi = mid;
				}
				if (lo > 0) {
					const struct elf_sym *s = &m->syms[lo - 1];
					__u64 delta = rel - s->addr;
					if ((s->size && delta < s->size) || (!s->size && delta < 0x10000)) {
						snprintf(buf, sz, "%s+0x%llx (%s)",
							 s->name, (unsigned long long)delta, m->short_name);
						return;
					}
				}
			}
			snprintf(buf, sz, "0x%llx (%s+0x%llx)",
				 (unsigned long long)ip, m->short_name,
				 (unsigned long long)(ip - m->start + m->file_off));
			return;
		}
		if (attempt == 0)
			refresh_vmas(pid);
	}
	snprintf(buf, sz, "0x%llx", (unsigned long long)ip);
}
