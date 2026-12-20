/** Wii apploader, based on apploader.c from the cubeboot-tools package.
 * Modified to support Wii, and stripped down to support normal discs.
 *
 * Copyright (C) 2008 marcan
 * Copyright (C) 2008 bushing
 * Copyright (C) 2005-2006 The GameCube Linux Team
 * Copyright (C) 2005,2006 Albert Herranz
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License
 * as published by the Free Software Foundation, version 2.
 *
 */

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "gcm.h"
#include "dol.h"

#define printf al_control.report
#define panic(...) { printf(__VA_ARGS__); while(1); }

#define DI_ALIGN_SHIFT	5
#define DI_ALIGN_SIZE	(1UL << DI_ALIGN_SHIFT)
#define DI_ALIGN_MASK	(~((1 << DI_ALIGN_SHIFT) - 1))

#define di_align(addr)	(void *) \
			((((unsigned long)(addr)) + \
				 DI_ALIGN_SIZE - 1) & DI_ALIGN_MASK)

struct dolphin_debugger_info {
	uint32_t		present;
	uint32_t		exception_mask;
	uint32_t		exception_hook_address;
	uint32_t		saved_lr;
	unsigned char		__pad1[0x10];
} __attribute__ ((__packed__));

struct dolphin_lowmem {
	struct gcm_disk_info	b_disk_info;

	uint32_t		a_boot_magic;
	uint32_t		a_version;

	uint32_t		b_physical_memory_size;
	uint32_t		b_console_type;

	uint32_t		a_arena_lo;
	uint32_t		a_arena_hi;
	void			*a_fst;
	uint32_t		a_fst_max_size;

	struct dolphin_debugger_info a_debugger_info;
	unsigned char		hook_code[0x60];

	uint32_t		o_current_os_context_phys;
	uint32_t		o_previous_os_interrupt_mask;
	uint32_t		o_current_os_interrupt_mask;

	uint32_t		tv_mode;
	uint32_t		b_aram_size;

	void			*o_current_os_context;
	void			*o_default_os_thread;
	void			*o_thread_queue_head;
	void			*o_thread_queue_tail;
	void			*o_current_os_thread;

	uint32_t		a_debug_monitor_size;
	void			*a_debug_monitor;

	uint32_t		a_simulated_memory_size;

	void			*a_bi2;

	uint32_t		b_bus_clock_speed;
	uint32_t		b_cpu_clock_speed;
} __attribute__ ((__packed__));

/*
 *
 */

static void al_enter(void (*report) (char *text, ...));
static int al_load(void **address, uint32_t * length, uint32_t * offset);
static void *al_exit(void);

/*
 * 
 */
struct apploader_control {
	unsigned 	step;
	unsigned long	fst_address;
	uint32_t	fst_offset;
	uint32_t	fst_size;
	unsigned long	bi2_address;
		void		(*report) (char *text, ...);
};

struct bootloader_control {
	void *entry_point;
	uint32_t offset;
	uint32_t size;
	uint32_t sects_bitmap;
	uint32_t all_sects_bitmap;
};


static struct dolphin_lowmem *lowmem =
			 (struct dolphin_lowmem *)0x80000000;

static struct apploader_control al_control = { .fst_size = ~0 };
static struct bootloader_control bl_control = { .size = ~0 };

static unsigned char di_buffer[DI_SECTOR_SIZE] __attribute__ ((aligned(32)));
static unsigned char header_buffer[sizeof(struct gcm_disk_header) + sizeof(struct gcm_disk_header_info)] __attribute__ ((aligned(32)));

struct gcm_disk_header *disk_header;
struct gcm_disk_header_info *disk_header_info;

/*
 * This is our particular "main".
 * It _must_ be the first function in this file.
 */
void al_start(void **enter, void **load, void **exit)
{
	al_control.step = 0;
	*enter = al_enter;
	*load = al_load;
	*exit = al_exit;
}

static void sync_cache(void *p, uint32_t n)
{
	uint32_t start, end;

	start = (uint32_t)p & ~31U;
	end = ((uint32_t)p + n + 31U) & ~31U;
	p = (void *)start;
	n = (end - start) >> 5;

	while (n--) {
		__asm__("dcbst 0,%0 ; icbi 0,%0" : : "b"(p));
		p = (void *)((uint32_t)p + 32U);
	}
	__asm__("sync ; isync");
}

static void sync_before_read(void *p, uint32_t n)
{
	uint32_t start, end;

	start = (uint32_t)p & ~31;
	end = ((uint32_t)p + n + 31) & ~31;
	n = (end - start) >> 5;

	while (n--) {
		__asm__("dcbf 0,%0" : : "b"(p));
		p += 32;
	}
	__asm__("sync");
}

/*
 * Report the current stack pointer alongside the FST range.  This helps
 * identify whether apploader/startup stack activity is colliding with FST.
 */
/*static void report_stack_and_fst(const char *stage)
{
	uint32_t stack_pointer;
	uint32_t fst_start = (uint32_t)al_control.fst_address;
	uint32_t fst_end = fst_start + al_control.fst_size;

	__asm__ volatile ("mr %0,1" : "=r"(stack_pointer));

	printf("[STACK-%s] Current r1: 0x%08X\n", stage, stack_pointer);
	printf("[STACK-%s] FST start:  0x%08X\n", stage, fst_start);
	printf("[STACK-%s] FST end:    0x%08X (exclusive)\n", stage, fst_end);
}*/

void memset(uint8_t *buf, int byte, int len) {
	int i;
	for(i=0; i<len; i++) buf[i] = byte;
}


/*
 * Loads a bitmap mask with all non-void sections in a DOL file.
 */
static int al_load_dol_sects_bitmap(struct dol_header *h)
{
	int i, sects_bitmap;

	sects_bitmap = 0;
	for (i = 0; i < DOL_MAX_SECT; i++) {
		/* zero here means the section is not in use */
		if (dol_sect_size(h, i) == 0)
			continue;

		sects_bitmap |= (1 << i);
	}
	return sects_bitmap;
}

/*
 * Determine the physical size of a DOL file from its section headers.
 * Section offsets and sizes are measured in bytes relative to the DOL start.
 */
static uint32_t al_get_dol_size(struct dol_header *h)
{
	uint64_t dol_size = DOL_HEADER_SIZE;
	uint64_t end;
	uint32_t offset;
	uint32_t size;
	int i;

	for (i = 0; i < DOL_MAX_SECT; i++) {
		offset = dol_sect_offset(h, i);
		size = dol_sect_size(h, i);

		if (size == 0)
			continue;

		end = (uint64_t)offset + size;
		if (end > UINT32_MAX)
			panic("DOL section size overflow\n");

		if (end > dol_size)
			dol_size = end;
	}

	return (uint32_t)dol_size;
}

/*
 * Ensure rounded DOL section reads remain before the FST.
 * Disc layout offsets are expressed in 4-byte units.
 */
static void al_check_dol_disc_bounds(struct dol_header *h)
{
	uint64_t dol_region_size;
	uint64_t read_size;
	uint64_t read_end;
	uint32_t offset;
	uint32_t size;
	int i;

	if (disk_header->layout.fst_offset <=
	    disk_header->layout.dol_offset) {
		panic("FST offset is before or overlaps DOL\n");
	}

	dol_region_size =
		((uint64_t)disk_header->layout.fst_offset -
		 disk_header->layout.dol_offset) * 4;

	if (dol_region_size < DOL_HEADER_SIZE)
		panic("DOL region is too small\n");

	for (i = 0; i < DOL_MAX_SECT; i++) {
		offset = dol_sect_offset(h, i);
		size = dol_sect_size(h, i);

		if (size == 0)
			continue;

		/* The disc read length is rounded up to a 32-byte boundary. */
		read_size = ((uint64_t)size + 31) & ~((uint64_t)31);
		read_end = (uint64_t)offset + read_size;

		if (read_end > dol_region_size)
			panic("DOL section read overlaps FST\n");
	}
}

/*
 * Checks if the DOL we are trying to boot is appropriate enough.
 */
static void al_check_dol(struct dol_header *h, uint32_t dol_length)
{
	int i, valid = 0;
	uint32_t value;

	/* now perform some sanity checks */
	for (i = 0; i < DOL_MAX_SECT; i++) {
		if (dol_sect_size(h, i) != 0) {
			/* DOL segments may not be physically stored in the header. */
			if (dol_sect_offset(h, i) < DOL_HEADER_SIZE) {
				panic("detected segment offset within DOL header\n");
			}

			/* Section file offsets must be aligned to 32 bytes. */
			value = dol_sect_offset(h, i);
			if (value != (uint32_t) di_align(value)) {
				panic("detected unaligned section offset\n");
			}

			/* The end of physical storage must be within the DOL file. */
			if (dol_sect_offset(h, i) > dol_length ||
			    dol_sect_size(h, i) >
			    dol_length - dol_sect_offset(h, i)) {
				panic("segment past DOL file size\n");
			}
		}

		/* Section memory addresses must be aligned to 32 bytes. */
		value = dol_sect_address(h, i);
		if (value != (uint32_t) di_align(value)) {
			panic("unaligned section address\n");
		}

		if (dol_sect_address(h, i) != 0) {
			/* we only should accept DOLs with segments above 2GB */
			if (!(dol_sect_address(h, i) & 0x80000000)) {
				panic("segment below 2GB\n");
			}
			/* we only accept DOLs below 0x81200000 */
			if (dol_sect_address(h, i) > 0x81200000) {
				panic("segment above 0x81200000\n");
			}
		}

		if (i < DOL_SECT_MAX_TEXT) {
			/* remember that entrypoint was in a code segment */
			if (h->entry_point >= dol_sect_address(h, i)
			    && h->entry_point < dol_sect_address(h, i) +
			    dol_sect_size(h, i))
				valid = 1;
		}
	}

	/* if there is a BSS segment it must^H^H^H^Hshould be above 2GB, too */
	if (h->address_bss != 0 && !(h->address_bss & 0x80000000)) {
		panic("BSS segment below 2GB\n");
	}

	/* if entrypoint is not within a code segment reject this file */
	if (!valid) {
		panic("entry point out of text segment\n");
	}

	/* we've got a valid dol if we got here */
	return;
}

/*
 * Initializes the apploader related stuff.
 * Called by the IPL.
 */
static void al_enter(void (*report) (char *text, ...))
{
	al_control.step = 1;
	al_control.report = report;
	printf("al_enter(%p)\n",report);
	if (report) {
		report("Wii Homebrew Apploader\n");
		report("By Albert Herranz, The GameCube Linux Team, marcan, and bushing\n");
	}

}

/*
 * This is the apploader main processing function.
 * Called by the IPL.
 */
static int al_load(void **address, uint32_t *length, uint32_t *offset)
{
	struct dol_header *dh;
	unsigned long lowest_start;
	int j, k;

	int need_more = 1; /* this tells the IPL if we need more data or not */

	printf("al_load: step %d\n",al_control.step);

	switch (al_control.step) {
	case 0:
		/* should not get here if al_enter was called */
	case 1:

		/* read sector 0, containing disk header and disk header info */
		*address = header_buffer;
		*length = (uint32_t) di_align(sizeof(*disk_header) + sizeof(*disk_header_info));
		*offset = 0;
		sync_before_read(*address, *length);

		al_control.step++;
		printf("Apploader: Reading header\n");
		break;
	case 2:
		disk_header = (struct gcm_disk_header *)header_buffer;
		disk_header_info = (struct gcm_disk_header_info *)(header_buffer + sizeof(*disk_header));
		printf("GameCode: %c%c%c%c\n",disk_header->info.game_code[0], disk_header->info.game_code[1], 
			   disk_header->info.game_code[2], disk_header->info.game_code[3] );
		printf("Game Name: %s\n",disk_header->game_name);
		
		bl_control.offset = disk_header->layout.dol_offset;

		/* request the .dol header */
		*address = di_buffer;
		*length = DOL_HEADER_SIZE;
		*offset = bl_control.offset;
		sync_before_read(*address, *length);

		bl_control.sects_bitmap = 0;
		al_control.step++;
		printf("Apploader: Reading DOL header\n");
		break;
	case 3:
		/* .dol header loaded */
		dh = (struct dol_header *)di_buffer;

		/* Calculate the actual DOL file size from its section headers. */
		bl_control.size = al_get_dol_size(dh);

		/* Validate the DOL and ensure its reads cannot overlap the FST. */
		al_check_dol(dh, bl_control.size);
		al_check_dol_disc_bounds(dh);

		/* save our entry point */
		bl_control.entry_point = (void *)dh->entry_point;

		/* pending and valid sections, respectively */
		bl_control.sects_bitmap = 0;
		bl_control.all_sects_bitmap = al_load_dol_sects_bitmap(dh);
		
		al_control.step++;
		// fall through
	case 4:
		dh = (struct dol_header *)di_buffer;

		/*
		 * Load the sections in ascending order.
		 * We need this because we are loading a bit more of data than
		 * strictly necessary on DOLs with unaligned lengths.
		 */

		/* find lowest start address for a pending section */
		lowest_start = 0xffffffff;
		for (j = -1, k = 0; k < DOL_MAX_SECT; k++) {
			/* continue if section is already done */
			if ((bl_control.sects_bitmap & (1 << k)) != 0)
				continue;
			/* do nothing for non sections */
			if (!(bl_control.all_sects_bitmap & (1 << k)))
				continue;
			/* found new candidate */
			if (dol_sect_address(dh, k) < lowest_start) {
				lowest_start = dol_sect_address(dh, k);
				j = k;
			}
		}
		/* mark section as being loaded */
		bl_control.sects_bitmap |= (1 << j);

		/* request a .dol section */
		*address = (void *)dol_sect_address(dh, j);;
		*length = (uint32_t) di_align(dol_sect_size(dh, j));
		*offset = bl_control.offset + (dol_sect_offset(dh, j)>>2);
		printf("Apploader: loading DOL section @ %p from 0x%x: 0x%x bytes\n",*address,*length,*offset<<2);

		sync_before_read(*address, *length);
		if (dol_sect_is_text(dh, j))
			sync_before_read(*address, *length);

		/* check if we are going to be done with all sections */
		if (bl_control.sects_bitmap == bl_control.all_sects_bitmap) {
			/* setup .bss section */
			if (dh->size_bss)
				memset((void *)dh->address_bss, 0,
				       dh->size_bss);

			/* bye, bye */
			al_control.step++;
		}
		break;
	case 5:
		/* DOL loaded, now read FST */

		al_control.fst_offset = disk_header->layout.fst_offset;
		al_control.fst_size = disk_header->layout.fst_size<<2;
		/*
		 * Keep the FST well below the top of MEM1.  Previous logs showed
		 * stack-like data overwriting the FST near 0x81700000, so leave
		 * an additional 1 MiB of space and place the FST below 0x81600000.
		 */
		al_control.fst_address = (0x81600000 - al_control.fst_size) & DI_ALIGN_MASK;
		//report_stack_and_fst("BEFORE-FST-READ");

		/* read fst.bin */
		*address = (void *)al_control.fst_address;
		*length = (uint32_t) di_align(al_control.fst_size);
		*offset = al_control.fst_offset;
		sync_before_read(*address, *length);

		al_control.step++;
		printf("Apploader: Loading FST\n");
		break;
	case 6:
		/* The FST read requested in case 5 has completed.  Inspect its tail
		 * before the following BI2 read can affect adjacent memory. */
		//report_stack_and_fst("AFTER-FST-READ");
		//printf("[FST-CHECK] Read completed\n");
		//printf("[FST-CHECK] Address: 0x%08lX\n",
		//       al_control.fst_address);
		//printf("[FST-CHECK] Size: 0x%08X (%u bytes)\n",
		//       al_control.fst_size, al_control.fst_size);
		//printf("[FST-CHECK] Disc offset: 0x%08X (0x%08X bytes)\n",
		//       al_control.fst_offset, al_control.fst_offset << 2);

		if (al_control.fst_size >= 128) {
			//volatile const unsigned char *fst =
			//	(volatile const unsigned char *)al_control.fst_address;
			//uint32_t i;
			//uint32_t start = al_control.fst_size - 128;

			/*printf("[FST-CHECK] Last 128 bytes (offset 0x%08X):\n",
			       start);
			for (i = 0; i < 128; i++) {
				printf("%02X ", fst[start + i]);
				if ((i & 15) == 15)
					printf("\n");
			}*/
		} else {
			printf("[FST-CHECK] FST is smaller than 128 bytes\n");
		}

		al_control.bi2_address = al_control.fst_address - 0x2000;

		/* read bi2.bin */
		*address = (void *)al_control.bi2_address;
		*length = 0x2000;
		*offset = 0x440 >> 2;
		sync_before_read(*address, *length);

		al_control.step++;
		printf("Apploader: Loading BI2\n");
		break;
	case 7:
		/* bi2.bin loaded */

		//report_stack_and_fst("AFTER-BI2-READ");
		lowmem->a_boot_magic = 0x0d15ea5e;
		lowmem->a_version = 1;
		
		//printf("[FST-POST-BI2] Checking FST after BI2 read\n");
		//printf("[FST-POST-BI2] Address: 0x%08lX\n",
       	//	al_control.fst_address);
		
		/*{
    		volatile unsigned char *fst =
        		(volatile unsigned char *)al_control.fst_address;
		
    		unsigned int start = al_control.fst_size - 128;
		
    		for (unsigned int i = 0; i < 128; ++i) {
        		printf("%02X ", fst[start + i]);
		
        		if ((i & 15) == 15)
            		printf("\n");
    		}
		}*/

		lowmem->a_arena_hi = al_control.fst_address;
		lowmem->a_fst = (void *)al_control.fst_address;
		lowmem->a_fst_max_size = al_control.fst_size;
		//memset(&lowmem->a_debugger_info, 0, sizeof(struct dolphin_debugger_info));
		//lowmem->a_debug_monitor_size = 0;
		lowmem->a_debug_monitor = (void *)0x81800000;
		lowmem->a_simulated_memory_size = 0x01800000;
		lowmem->a_bi2 = (void *)al_control.bi2_address;
		sync_cache(lowmem, sizeof(*lowmem));

		*length = 0;
		need_more = 0;
		printf("Apploader: Processing complete\n");
		al_control.step++;
		break;
	default:
		al_control.step++;
		break;
	}

	return need_more;
}

/*
 *
 */
static void *al_exit(void)
{
	//volatile const unsigned char *fst =
	//	(volatile const unsigned char *)al_control.fst_address;
	//uint32_t i;
	//uint32_t start;

	/*report_stack_and_fst("AL-EXIT");
	printf("[FST-EXIT] Apploader is exiting\n");
	printf("[FST-EXIT] FST address: 0x%08lX\n",
	       al_control.fst_address);
	printf("[FST-EXIT] FST size: 0x%08X\n",
	       al_control.fst_size);*/

	if (al_control.fst_size >= 128) {
		/*start = al_control.fst_size - 128;
		printf("[FST-EXIT] Last 128 bytes:\n");

		for (i = 0; i < 128; i++) {
			printf("%02X ", fst[start + i]);
			if ((i & 15) == 15)
				printf("\n");
		}*/
	} else {
		printf("[FST-EXIT] FST is smaller than 128 bytes\n");
	}

	printf("[FST-EXIT] Check complete\n");
	printf("al_exit() = %p\n", bl_control.entry_point);
	return bl_control.entry_point;
}
