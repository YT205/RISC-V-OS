/*! @file ktfs.c‌‌‍‍‌‍⁠‌‌​‌‌‌⁠‍‌‌​⁠‍‌‌‌‍​⁠‍‌‌‍⁠​‌‌‍‌​⁠​‍‌‌‌‌‌⁠‍‍‌​⁠⁠‌‌‌​‌​‌‍‌‍‌‍‌‌‍‍​⁠​⁠‌​‍‍‌⁠‌‍‌‍‌​‌‌‍​‌​​‍‌‍‌‍‌​⁠‍‌‍‍‍‌​​‌​⁠⁠‌
    @brief KTFS Implementation.
    @copyright Copyright (c) 2024-2025 University of Illinois

*/

#include <stddef.h>
#include <stdint.h>
#ifdef KTFS_TRACE
#define TRACE
#endif

#ifdef KTFS_DEBUG
#define DEBUG
#endif

#include "ktfs.h"

#include "cache.h"
#include "console.h"
#include "device.h"
#include "devimpl.h"
#include "error.h"
#include "filesys.h"
#include "fsimpl.h"
#include "heap.h"
#include "misc.h"
#include "string.h"
#include "thread.h"
#include "uio.h"
#include "uioimpl.h"

// INTERNAL TYPE DEFINITIONS
//

/// @brief File struct for a file in the Keegan Teal Filesystem
struct ktfs_file {
    struct uio * uio;
    uint64_t size;
    uint64_t pos;
    struct cache * cache;
    struct ktfs_inode inode;
    struct ktfs_dir_entry dentry;
    struct ktfs_superblock s;
};
// struct ktfs_file* openned_file;
struct ktfs_state { // tiny wrapper object for later ktfs calls
    struct filesystem base; // real filesystem instance for our VFS
    struct cache * cache; // cache for this mount
    struct ktfs_superblock s; // copy of the super block
};

struct ktfs_listing {
    struct uio uio;
    struct cache *cache;
    struct ktfs_superblock *s;
    uint64_t idx;
};

// static struct ktfs_state * state = NULL;
struct uio_intf * ktfs_inf;

// INTERNAL FUNCTION DECLARATIONS
//

int ktfs_open(struct filesystem* fs, const char* name, struct uio** uioptr);
void ktfs_close(struct uio* uio);
int get_free_data_block(struct ktfs_file *kf);
int get_free_inode_block(struct ktfs_file *kf);
int remove_used_data_block(struct ktfs_file *kf, int db_num);
int remove_used_inode(struct ktfs_file *kf, int i_num);
int ktfs_cntl(struct uio* uio, int cmd, void* arg);
long ktfs_fetch(struct uio* uio, void* buf, unsigned long len);
long ktfs_store(struct uio* uio, const void* buf, unsigned long len);
int ktfs_create(struct filesystem* fs, const char* name);
int ktfs_delete(struct filesystem* fs, const char* name);
void ktfs_flush(struct filesystem* fs);

void ktfs_listing_close(struct uio* uio);
long ktfs_listing_read(struct uio* uio, void* buf, unsigned long bufsz);

struct uio_intf ktfs_listing_intf = {
    .read = ktfs_listing_read,
    .close = ktfs_listing_close
};

/**
 * @brief Mounts the file system with associated backing cache
 * @param cache Pointer to cache struct for the file system
 * @return 0 if mount successful, negative error code if error
 */
int mount_ktfs(const char* name, struct cache* cache) {
    // FIXME
    // kprintf("here in mount\n");
    if (!name || !cache)
        return -EINVAL;

    void *super;
    struct ktfs_state * state = kcalloc(1, sizeof(struct ktfs_state));

    // read the cache and fill superblock
    // kprintf("passed in here\n");

    if (cache_get_block(cache, 0, &super)){
        // kprintf("failed here");
        return -EINVAL;
    }

    struct ktfs_superblock s; // make a copy of the superblock
    memcpy(&s, super, sizeof(s));

    cache_release_block(cache, super, 0);


    // allocate ktfs_state and store cache + superblock
    // struct ktfs_state *state = kcalloc(1, sizeof(*state));
    if (state == NULL)
        return -ENOMEM;
    state->cache = cache;
    state->s = s;

    // Store the storage interface pointer so we don't lose it

    // fill the new allocation with actual ktfs operations
    state->base.open = ktfs_open;
    state->base.create = ktfs_create;
    state->base.delete = ktfs_delete;
    state->base.flush = ktfs_flush;

    ktfs_inf = kcalloc(1, sizeof(struct uio_intf));//unsure make sure to free somewhere
    ktfs_inf->close = &ktfs_close;
    ktfs_inf->cntl = &ktfs_cntl;
    ktfs_inf->read = &ktfs_fetch;
    // kprintf("got to setting tetch\n");
    ktfs_inf->write = &ktfs_store;
    // kprintf("cache ptr: %x\n", state->cache);

    // attach the vfs
    if(attach_filesystem(name, &state->base)){
        kfree(state); 
        return -EINVAL;
    }
    // filesystem = getfs(name);

    return 0;
}

/**
 * @brief Opens a file or ls (listing) with the given name and returns a pointer to the uio through
 * the double pointer
 * @param name The name of the file to open or "\" for listing (CP3)
 * @param uioptr Will return a pointer to a file or ls (list) uio pointer through this double
 * pointer
 * @return 0 if open successful, negative error code if error
 */
int ktfs_open(struct filesystem* fs, const char* name, struct uio** uioptr) {
    // kprintf("here in open\n\n ");
    // kprintf("cache ptr: %x\n", state->cache);
    // FIXME
    if (fs == NULL || uioptr == NULL)
        return -EINVAL;

    struct ktfs_state *state = (void*)fs - offsetof(struct ktfs_state, base); // start of ktfs_state

    if (name == NULL || name[0] == '\0') {
        struct ktfs_listing *list = kcalloc(1, sizeof(struct ktfs_listing));
        if (!list){
            return -ENOMEM;
        }
        uio_init1(&list->uio, &ktfs_listing_intf);
        list->cache = state->cache;
        list->s = &state->s;
        list->idx = 0;
        *uioptr = &list->uio;
        return 0;
    }

    size_t n = strlen(name);
    if (n == 0 || n > KTFS_MAX_FILENAME_LEN){
        return -EINVAL;
    }

    struct ktfs_file * openned_file = kcalloc(1, sizeof(struct ktfs_file));
    *uioptr = kcalloc(1, sizeof(struct uio));
    uio_init1(*uioptr, ktfs_inf);
    openned_file->uio = *uioptr;
    
    struct cache * cache = state->cache; // cache per-mount
    struct ktfs_superblock * superblock = &state->s;

    // 1 + k + b (inode block 0)
    uint32_t ib0 = 1 + superblock->inode_bitmap_block_count + superblock->bitmap_block_count;
    uint32_t db0 = ib0 + superblock->inode_block_count; // 1 + k + b + n (1 + last inode)

    // EX: 4 inode blocks, inodes 0..63   |     block = (ib0 + n/16) - n = inode number
    // I-block 0 (ib0 + 0); 0,15   |   I-block 1 (1b0 + 1); 16, 31 ...

    // find root node
    char *root_dir_inode;
    if (cache_get_block(cache, (((superblock->root_directory_inode)/16)+ib0)*(512), (void**)&root_dir_inode)){
        return -EINVAL;
    }

    struct ktfs_inode * arr = (struct ktfs_inode *)root_dir_inode;
    struct ktfs_inode root = arr[(superblock->root_directory_inode)%16];

    struct ktfs_dir_entry* cur_ktfs;

    cache_release_block(cache, root_dir_inode, 0);
    // cache_release_block(cache, cache_p, 0);

    char * cache_p1;

    // traverse dentries to match name

    // int inodes_in_use = root.size/KTFS_DENSZ;
    char flag = 0;
    uint16_t inode_num;
    for(int i = 0; i < 4; i++){
        if(cache_get_block(cache, (root.block[i]+db0)*(512), (void**)&cache_p1)){
            return -EINVAL;
        }
        char * cur = cache_p1;
        for(int j = 0; j < KTFS_BLKSZ; j+= 16){
            cur_ktfs = (struct ktfs_dir_entry*)(&cur[j]);
            if(strcmp(cur_ktfs->name, name) == 0){
                // kprintf("Found matching name: %x\n", cur_ktfs);
                inode_num = cur_ktfs->inode;
                flag = 1;
                // openned_file->dentry = *cur_ktfs;
                break;
            }
        }
        cache_release_block(cache, cache_p1, 0);
        if(flag){
            break;
        }
    }

    char * cache_p2;
    uint32_t * indirect_numbers;

    if(flag==0){
        if(cache_get_block(cache, (root.indirect+db0)*512, (void**)&indirect_numbers)){
            return -EINVAL;
        }
        for(int i = 0; i < KTFS_BLKSZ/4; i++){
            if(cache_get_block(cache, (indirect_numbers[i]+db0)*512, (void**)&cache_p2)){
                return -EINVAL;
            }
            char * cur = cache_p2;
            for(int j = 0; j < KTFS_BLKSZ; j+= 16){
                cur_ktfs = (struct ktfs_dir_entry*)(&cur[j]);
                if(strcmp(cur_ktfs->name, name) == 0){
                    inode_num = cur_ktfs->inode;
                    flag = 1;
                    // openned_file->dentry = *cur_ktfs;
                    break;
                }
            }
            cache_release_block(cache, cache_p2, 0);
            if(flag){
                break;
            }
        }
        cache_release_block(cache, indirect_numbers, 0);
    }
    
    char * cache_p3;
    uint32_t * indirect_numbers1;
    uint32_t * double_indirect_numbers;

    if(flag == 0){
        if(cache_get_block(cache, (root.dindirect[0]+db0)*(512), (void**)&double_indirect_numbers)){
            return -EINVAL;
        }
        for(int k = 0; k < 512/4; k++){
            if(cache_get_block(cache, (double_indirect_numbers[k]+db0)*(512), (void**)&indirect_numbers1)){
                return -EINVAL;
            }
            for(int i = 0; i < 512/4; i++){
                if(cache_get_block(cache, (indirect_numbers1[i]+db0)*(512), (void**)&cache_p3)){
                    return -EINVAL;
                }
                char * cur = cache_p3;
                for(int j = 0; j < KTFS_BLKSZ; j+= 16){
                    cur_ktfs = (struct ktfs_dir_entry*)(&cur[j]);
                    if(strcmp(cur_ktfs->name, name) == 0){
                        inode_num = cur_ktfs->inode;
                        flag = 1;
                        // openned_file->dentry = *cur_ktfs;
                        break;
                    }
                }
                cache_release_block(cache, cache_p3, 0);
                if(flag){
                    break;
                }
            }
            cache_release_block(cache, indirect_numbers1, 0);
            if(flag){
                break;
            }
        }
        cache_release_block(cache, double_indirect_numbers, 0);
    }

    char * cache_p4;
    uint32_t * indirect_numbers2;
    uint32_t * double_indirect_numbers1;

    if(flag == 0){
        if(cache_get_block(cache, (root.dindirect[1]+db0)*(512), (void**)&double_indirect_numbers1)){
            return -EINVAL;
        }
        for(int k = 0; k < 512/4; k++){
            if(cache_get_block(cache, (double_indirect_numbers[k]+db0)*(512), (void**)&indirect_numbers2)){
                return -EINVAL;
            }
            for(int i = 0; i < 512/4; i++){
                if(cache_get_block(cache, (indirect_numbers2[i]+db0)*(512), (void**)&cache_p4)){
                    return -EINVAL;
                }
                char * cur = cache_p4;
                for(int j = 0; j < KTFS_BLKSZ; j+= 16){
                    cur_ktfs = (struct ktfs_dir_entry*)(&cur[j]);
                    if(strcmp(cur_ktfs->name, name) == 0){
                        inode_num = cur_ktfs->inode;
                        flag = 1;
                        // openned_file->dentry = *cur_ktfs;
                        break;
                    }
                }
                cache_release_block(cache, cache_p4, 0);
            }
            cache_release_block(cache, indirect_numbers2, 0);
        }
        cache_release_block(cache, double_indirect_numbers1, 0);
    }

    if(flag == 0){
        kfree(openned_file);
        return -ENOENT;
    }

    // kprintf("Found matching name: %x\n", cur_ktfs);
    openned_file->dentry = *cur_ktfs;
    openned_file->cache = cache;
    openned_file->pos = 0;
    openned_file->s = *superblock;
    uint32_t inode_block = inode_num/16;
    char * inodes_in_block;
        //kprintf("here in open\n\n ");

    cache_get_block(cache, (inode_block+ib0)*512, (void**)&inodes_in_block);

    struct ktfs_inode* inodes_in_block_ptr = (struct ktfs_inode*)inodes_in_block;
    struct ktfs_inode cur_inode = inodes_in_block_ptr[inode_num%16];

    openned_file->inode = cur_inode;
    openned_file->size = cur_inode.size;
    // kprintf("Inode Num: %d \nFirst Block: %d \n", cur_inode.size, cur_inode.block[0]);

    cache_release_block(cache, inodes_in_block, 0);

    return 0;
}

/**
 * @brief Closes the file that is represented by the uio struct
 * @param uio The file io to be closed
 * @return None
 */
void ktfs_close(struct uio* uio) {
    // FIXME
    if (!uio)
        return;
    struct ktfs_file * openned_file = (void*)uio + 32;
    // uio->intf->close(uio);

    // struct ktfs_file* kf = (struct ktfs_file*)uio;
    kfree(uio);
    kfree(openned_file);
}

/**
 * @brief Reads data from file attached to uio into provided argument buffer
 * @param uio uio of file to be read
 * @param buf Buffer to be filled
 * @param len Number of bytes to read
 * @return Number of bytes read if successful, negative error code if error
 */
long ktfs_fetch(struct uio* uio, void* buf, unsigned long len) {
    // FIXME
    if (!uio || !buf)
        return -EINVAL;
    
    uint8_t * cache_p;
    uint8_t * cache_p1;
    uint8_t * cache_p2;
    uint32_t * indirect_numbers;
    uint32_t * indirect_numbers1;
    uint32_t * double_indirect_numbers;
    uint8_t* file = (uint8_t*) buf;

    struct ktfs_file * openned_file = (void*)uio + 32; // start of ktfs_state

    // kprintf("pos in fetch: %d\n", openned_file->pos);
    if(openned_file->pos > openned_file->size){
        return 0;
    }

    if(openned_file->pos + len > openned_file->size){
        len = openned_file->size - openned_file->pos;
    }

    struct cache* cache = openned_file->cache; 
    struct ktfs_inode* cur_data = &(openned_file->inode);

    int offset = openned_file->pos % 512;
    size_t cur_size_data = 0;

    int loop_ptr = len/512;
    int end_rem = len%512;
    int beg_rem;
    if(end_rem > 0){
        loop_ptr += 1;
    }
    if(openned_file->pos%512 + len%512 > 512){
        loop_ptr += 1;
    }
    if(offset != 0){
        beg_rem = 512 - offset;
        if(beg_rem > len){
            beg_rem = len;
        }
    } else {
        beg_rem = 0;
    }
    
    end_rem -= beg_rem;
    int start_loop = openned_file->pos/512;
    loop_ptr += start_loop;

    // 1 + k + b (inode block 0)
    uint32_t ib0 = 1 + openned_file->s.inode_bitmap_block_count + openned_file->s.bitmap_block_count;
    uint32_t db0 = ib0 + openned_file->s.inode_block_count; // 1 + k + b + n (1 + last inode)
    

    for(int i = start_loop; i < loop_ptr; i++){
        if(i == start_loop && beg_rem > 0){
            cur_size_data = beg_rem;
            offset = openned_file->pos % 512;
        } else if(i+1 == loop_ptr && end_rem > 0){
            cur_size_data = end_rem;
            offset = 0;
        } else {
            cur_size_data = 512;
            offset = 0;
        }
        if(i < 4){
            if(cache_get_block(cache, (cur_data->block[i]+db0)*512, (void**)&cache_p)){
                return -EINVAL;
            }
            memcpy(file, cache_p + offset, cur_size_data);
            cache_release_block(cache, cache_p, 0);
        }else if(i < 4+(512/4)){
            // struct ktfs_data_block * data_blk;
            if(cache_get_block(cache, (cur_data->indirect+db0)*512,(void**)&indirect_numbers)){
                return -EINVAL;
            }
            if(cache_get_block(cache, (indirect_numbers[i-4]+db0)*512, (void**)&cache_p1)){
                return -EINVAL;
            }
            memcpy(file, cache_p1 + offset, cur_size_data);
            cache_release_block(cache, cache_p1, 0);
            cache_release_block(cache, indirect_numbers,0);
        }else{
            int j = 0;
            if(i >= 4+128+(128*128)){
                j = 1;
                i -= (128*128);
            }
            if(cache_get_block(cache, (cur_data->dindirect[j]+db0)*512,(void**)&double_indirect_numbers)){
                return -EINVAL;
            }
            if(cache_get_block(cache, (double_indirect_numbers[(i-4-128)/128]+db0)*512,(void**)&indirect_numbers1)){
                return -EINVAL;
            }
            if(cache_get_block(cache, (indirect_numbers1[(i-4-128)%128]+db0)*512, (void**)&cache_p2)){//todo
                return -EINVAL;
            }
            memcpy(file, cache_p2 + offset, cur_size_data);
            cache_release_block(cache, cache_p2, 0);
            cache_release_block(cache, indirect_numbers1,0);
            cache_release_block(cache, double_indirect_numbers, 0);
            if(j==1){
                i += (128*128);
            }
        }
        file += cur_size_data;
    }

    openned_file->pos += len;
    return len;
}

/**
 * @brief Write data from the provided argument buffer into file attached to uio
 * @param uio The file to be written to
 * @param buf The buffer to be read from
 * @param len Number of bytes to write from the buffer to the file
 * @return Number of bytes written from the buffer to the file system if sucessful, negative error
 * code if error
 */
long ktfs_store(struct uio* uio, const void* buf, unsigned long len) {
    // FIXME
    if (!uio || !buf){
        return -EINVAL;
    }

    uint8_t * cache_p;
    uint8_t * cache_p1;
    uint8_t * cache_p2;
    uint32_t * indirect_numbers;
    uint32_t * indirect_numbers1;
    uint32_t * double_indirect_numbers;
    uint8_t* file = (uint8_t*) buf;

    struct ktfs_file * openned_file = (void*)uio + 32;

    if (len == 0){
        return 0;
    }

    // add logic/segment if we need to write past current end
    // extend the file first via SETEND

    uint64_t new_size = (uint64_t)len;
    if ((openned_file->pos + new_size) > openned_file->size){
        unsigned long long amt = (openned_file->pos + new_size);
        if (ktfs_cntl(uio, FCNTL_SETEND, &amt) != 0){
            return -EINVAL;
        }
        openned_file->size = amt;
    }

    struct cache* cache = openned_file->cache; 
    struct ktfs_inode* cur_data = &(openned_file->inode);

    int offset = openned_file->pos % 512;
    size_t cur_size_data = 0;

    int loop_ptr = len/512;
    int end_rem = len%512;
    int beg_rem;
    if(end_rem > 0){
       loop_ptr += 1;
    }
    if(openned_file->pos%512 + len%512 > 512){
        loop_ptr += 1;
    }
    if(offset != 0){
        beg_rem = 512 - offset;
        if(beg_rem > len){
            beg_rem = len;
        }
    } else {
        beg_rem = 0;
    }

    end_rem -= beg_rem;
    int start_loop = openned_file->pos/512;
    loop_ptr += start_loop;

    // 1 + k + b (inode block 0)
    uint32_t ib0 = 1 + openned_file->s.inode_bitmap_block_count + openned_file->s.bitmap_block_count;
    uint32_t db0 = ib0 + openned_file->s.inode_block_count; // 1 + k + b + n (1 + last inode)

    for(int i = start_loop; i < loop_ptr; i++){
        if(i == start_loop && beg_rem > 0){
            cur_size_data = beg_rem;
            offset = openned_file->pos % 512;
        } else if(i+1 == loop_ptr && end_rem > 0){
            cur_size_data = end_rem;
            offset = 0;
        } else {
            cur_size_data = 512;
            offset = 0;
        }
        if(i < 4){
            if(cache_get_block(cache, (cur_data->block[i]+db0)*512, (void**)&cache_p)){
                return -EINVAL;
            }
            memcpy(cache_p + offset, file, cur_size_data);
            cache_release_block(cache, cache_p, 1);
        }else if(i < 4+(512/4)){
            // struct ktfs_data_block * data_blk;
            if(cache_get_block(cache, (cur_data->indirect+db0)*512,(void**)&indirect_numbers)){
                return -EINVAL;
            }
            if(cache_get_block(cache, (indirect_numbers[i-4]+db0)*512, (void**)&cache_p1)){
                return -EINVAL;
            }
            memcpy(cache_p1 + offset, file, cur_size_data);
            cache_release_block(cache, cache_p1, 1);
            cache_release_block(cache, indirect_numbers,0);
        }else{
            int j = 0;
            if(i >= 4+128+(128*128)){
                j = 1;
                i -= (128*128);
            }
            if(cache_get_block(cache, (cur_data->dindirect[j]+db0)*512,(void**)&double_indirect_numbers)){
                return -EINVAL;
            }
            if (cache_get_block(cache, (double_indirect_numbers[(i - 4 - 128) / 128] + db0) * 512, (void**)&indirect_numbers1)) {
                return -EINVAL;
            }
            if (cache_get_block(cache,(indirect_numbers1[(i - 4 - 128) % 128] + db0) * 512,(void**)&cache_p2)) {
                return -EINVAL;
            }
            memcpy(cache_p2 + offset, file, cur_size_data);
            cache_release_block(cache, cache_p2, 1);
            cache_release_block(cache, indirect_numbers1,0);
            cache_release_block(cache, double_indirect_numbers, 0);
            if(j==1){
                i += (128*128);
            }
        }
        file += cur_size_data;
    }

    openned_file->pos += len;
    return len;
}

/**
 * @brief Create a new file in the file system
 * @param fs The file system in which to create the file
 * @param name The name of the file
 * @return 0 if successful, negative error code if error
 */
int ktfs_create(struct filesystem* fs, const char* name)
{
    if (!fs || !name){ // check for NULL
        return -EINVAL;
    }

    size_t n = strlen(name);    // compute length, if empty or >limit then invalid
    if (n == 0 || n > KTFS_MAX_FILENAME_LEN)
        return -EINVAL;

    //kprintf("ktfs_create: name=%s\n", name);

    // ktfs object, block cahce interface, superblock
    struct ktfs_state *state = (void*)fs - offsetof(struct ktfs_state, base);
    struct cache *cache = state->cache;
    struct ktfs_superblock *superblock = &state->s;

    uint32_t ib0 = 1 + superblock->inode_bitmap_block_count + superblock->bitmap_block_count; // idx of first inode table block and first data blcok
    uint32_t db0 = ib0 + superblock->inode_block_count;

    //kprintf("ib0=%u db0=%u root_inode=%u\n",ib0, db0, superblock->root_directory_inode);

    char *root_dir_inode; // load root directory inode
    if (cache_get_block(cache,(((superblock->root_directory_inode)/16)+ib0)*512,(void**)&root_dir_inode)){
        return -EINVAL;
    }

    struct ktfs_inode *arr = (struct ktfs_inode*)root_dir_inode;
    struct ktfs_inode root = arr[(superblock->root_directory_inode) % 16];
    

    //kprintf("root_size_before=%u\n", root.size);

    struct ktfs_dir_entry *cur_ktfs;

    cache_release_block(cache, root_dir_inode, 0);

    char *cache_p1, *cache_p2, *cache_p3, *cache_p4; // declare traversal pointers (just like open just decalred everything here)
    uint32_t *indirect_numbers, *indirect_numbers1, *indirect_numbers2;
    uint32_t *double_indirect_numbers, *double_indirect_numbers1;

    // check for duplciate files
   // kprintf("start dentry traversal\n");


   // traversals are like open, we dont use flags b/c we're just finding duplciate, and we dont have to do
   // anything after, if duplicate then return
    //direct
    for (int i = 0; i < 4; i++) {

        if (cache_get_block(cache, (root.block[i] + db0) * 512, (void**)&cache_p1)){
            return -EINVAL;
        }
        char *cur = cache_p1;
        for (int j = 0; j < KTFS_BLKSZ; j += 16) {
            cur_ktfs = (struct ktfs_dir_entry*)(&cur[j]);
            // if (cur_ktfs->inode != 0) {
            //     kprintf("dentry before: inode=%u name=%s\n",cur_ktfs->inode, cur_ktfs->name);
            // }
            if (strcmp(cur_ktfs->name, name) == 0) {
                cache_release_block(cache, cache_p1, 0);
                return -EINVAL;
            }
        }
        cache_release_block(cache, cache_p1, 0);
    }

    //indirect
    if (cache_get_block(cache, (root.indirect + db0) * 512,(void**)&indirect_numbers)){
        return -EINVAL;
    }
    for (int i = 0; i < KTFS_BLKSZ/4; i++) {
        if (indirect_numbers[i] == 0) // no block so skip
            continue;

        if (cache_get_block(cache, (indirect_numbers[i] + db0) * 512,(void**)&cache_p2)) { // if tehres a blcok load the data
            cache_release_block(cache, indirect_numbers, 0);
            return -EINVAL;
        }

        char *cur = cache_p2;

        for (int j = 0; j < KTFS_BLKSZ; j += 16) { // same as blocks
            cur_ktfs = (struct ktfs_dir_entry*)(&cur[j]);

            // if (cur_ktfs->inode != 0) {
            //     kprintf("dentry before: inode=%u name=%s\n",cur_ktfs->inode, cur_ktfs->name);
            // }

            if (strcmp(cur_ktfs->name, name) == 0) {
                cache_release_block(cache, cache_p2, 0); // release blocks + indirect (if duplicate)
                cache_release_block(cache, indirect_numbers, 0);
                return -EINVAL;
            }
        }

        cache_release_block(cache, cache_p2, 0);
    }

    cache_release_block(cache, indirect_numbers, 0);

    // double i [0]
    if (cache_get_block(cache, (root.dindirect[0] + db0) * 512,(void**)&double_indirect_numbers)){
        return -EINVAL;
    }

    for (int k = 0; k < KTFS_BLKSZ/4; k++) {
        if (double_indirect_numbers[k] == 0) // skip unused
            continue;

        if (cache_get_block(cache, (double_indirect_numbers[k] + db0) * 512,(void**)&indirect_numbers1)) {
            cache_release_block(cache, double_indirect_numbers, 0);
            return -EINVAL;
        }

        for (int i = 0; i < KTFS_BLKSZ/4; i++) {
            if (indirect_numbers1[i] == 0)
                continue;

            if (cache_get_block(cache, (indirect_numbers1[i] + db0) * 512,(void**)&cache_p3)) {
                cache_release_block(cache, indirect_numbers1, 0);
                cache_release_block(cache, double_indirect_numbers, 0);
                return -EINVAL;
            }

            char *cur = cache_p3;

            for (int j = 0; j < KTFS_BLKSZ;j += 16) {
                cur_ktfs = (struct ktfs_dir_entry*)(&cur[j]);

                // if (cur_ktfs->inode != 0) {
                //     kprintf("dentry before: inode=%u name=%s\n", cur_ktfs->inode, cur_ktfs->name);
                // }

                if (strcmp(cur_ktfs->name, name) == 0) {
                    cache_release_block(cache, cache_p3, 0);
                    cache_release_block(cache, indirect_numbers1, 0);
                    cache_release_block(cache, double_indirect_numbers, 0);
                    return -EINVAL;
                }
            }

            cache_release_block(cache, cache_p3, 0);
        }

        cache_release_block(cache, indirect_numbers1, 0);
    }

    cache_release_block(cache, double_indirect_numbers, 0);

    // double i [1] // same logic as double i [0]
    if (cache_get_block(cache, (root.dindirect[1] + db0) * 512,(void**)&double_indirect_numbers1)){
        return -EINVAL;
    }

    for (int k = 0; k < KTFS_BLKSZ/4; k++) {
        if (double_indirect_numbers1[k] == 0)
            continue;
        if (cache_get_block(cache, (double_indirect_numbers1[k] + db0) * 512,(void**)&indirect_numbers2)) {
            cache_release_block(cache, double_indirect_numbers1, 0);
            return -EINVAL;
        }

        for (int i = 0; i < KTFS_BLKSZ/4; i++) {
            if (indirect_numbers2[i] == 0)
                continue;

            if (cache_get_block(cache, (indirect_numbers2[i] + db0) * 512,(void**)&cache_p4)) {
                cache_release_block(cache, indirect_numbers2, 0);
                cache_release_block(cache, double_indirect_numbers1, 0);
                return -EINVAL;
            }

            char *cur = cache_p4;
            for (int j = 0; j < KTFS_BLKSZ; j += 16) {
                cur_ktfs = (struct ktfs_dir_entry*)(&cur[j]);

                // if (cur_ktfs->inode != 0) {
                //     kprintf("dentry before: inode=%u name=%s\n", cur_ktfs->inode, cur_ktfs->name);
                // }

                if (strcmp(cur_ktfs->name, name) == 0) {
                    cache_release_block(cache, cache_p4, 0);
                    cache_release_block(cache, indirect_numbers2, 0);
                    cache_release_block(cache, double_indirect_numbers1, 0);
                    return -EINVAL;
                }
            }

            cache_release_block(cache, cache_p4, 0);
        }

        cache_release_block(cache, indirect_numbers2, 0);
    }

    cache_release_block(cache, double_indirect_numbers1, 0);

    // kprintf("end dentry traversal\n");

    // allocate new inode

    uint32_t new_inode = 0; // index of new inode
    int inode_found = 0; // flag for when free inode found

    // kprintf("start inode alloc\n");

        char *bmp; // pointer to bitmap block
        uint32_t bmp0 = 1; // inode bitmap starts at block 1

        for (int blk = 0; blk < (int)superblock->inode_bitmap_block_count && !inode_found; blk++) { // loop thru inode bitmap blocks
            if (cache_get_block(cache, (bmp0 + blk) * 512, (void**)&bmp)){
                return -EINVAL;
            }
            for (int byte = 0; byte < 512 && !inode_found; byte++) { // byte by byte // flag for inode free
                for (int bit = 0; bit < 8; bit++) { // bit by bit
                    if (!(bmp[byte] & (1 << bit))) { // check bit
                        bmp[byte] |= (1 << bit);

                        cache_release_block(cache, bmp, 1);
                        new_inode = blk * 4096 + byte * 8 + bit; // calc inode number
                        inode_found = 1;
                        break;
                    }
                }
            }

            if (!inode_found)
                cache_release_block(cache, bmp, 0);
        }

        if (!inode_found){
            return -EINVAL;
        }

    // kprintf("new_inode=%u\n", new_inode);
    // kprintf("end inode alloc\n");

    // insert new dentry

    // kprintf("start insert\n");

    int inserted = 0; // flag for wehn dentry is palced

    // direct (similair logic as before)
    for (int i = 0; i < 4 && !inserted; i++) {
        if (cache_get_block(cache, (root.block[i] + db0) * 512,(void**)&cache_p1)){
            return -EINVAL;
        }

        char *cur = cache_p1;

        for (int j = 0; j < KTFS_BLKSZ; j += 16) {
            cur_ktfs = (struct ktfs_dir_entry*)(&cur[j]);
            if (cur_ktfs->inode == 0) {
                // kprintf("insert direct: blk=%d slot=%d\n", i, j / 16);

                strncpy(cur_ktfs->name, name, KTFS_MAX_FILENAME_LEN + 1); // write name into found dentry
                cur_ktfs->inode = new_inode;
                cache_release_block(cache, cache_p1, 1);
                root.size += sizeof(struct ktfs_dir_entry); // increase root dir size
                inserted = 1; // dentry found
                break;
            }
        }

        if (!inserted)
            cache_release_block(cache, cache_p1, 0);
    }

    //indirect (repeated logic)
    if (!inserted) {
        if (cache_get_block(cache, (root.indirect + db0) * 512,(void**)&indirect_numbers)){
            return -EINVAL;
        }

        for (int i = 0; i < KTFS_BLKSZ/4 && !inserted; i++) {
            if (cache_get_block(cache, (indirect_numbers[i] + db0)*512,(void**)&cache_p2)) {
                cache_release_block(cache, indirect_numbers, 0);
                return -EINVAL;
            }

            char *cur = cache_p2;

            for (int j = 0; j < KTFS_BLKSZ;j += 16) {

                cur_ktfs = (struct ktfs_dir_entry*)(&cur[j]);

                if (cur_ktfs->inode == 0) {
                    // kprintf("insert indirect: idx=%d slot=%d\n",i, j / 16);

                    strncpy(cur_ktfs->name, name, KTFS_MAX_FILENAME_LEN + 1);
                    cur_ktfs->inode = new_inode;
                    cache_release_block(cache, cache_p2, 1);
                    cache_release_block(cache, indirect_numbers, 0);
                    root.size += sizeof(struct ktfs_dir_entry);
                    inserted = 1;
                    break;
                }
            }

            if (!inserted){
                cache_release_block(cache, cache_p2, 0);
            }
        }

        if (!inserted){
            cache_release_block(cache, indirect_numbers, 0);
        }
    }

    //dinderect 0 (repeated logic x2)
    if (!inserted) {
        if (cache_get_block(cache, (root.dindirect[0] + db0) * 512,(void**)&double_indirect_numbers)){
            return -EINVAL;
        }

        for (int k = 0; k < KTFS_BLKSZ/4 && !inserted; k++) {
            if (cache_get_block(cache, (double_indirect_numbers[k] + db0)*512,(void**)&indirect_numbers1)) {
                cache_release_block(cache, double_indirect_numbers, 0);
                return -EINVAL;
            }

            for (int i = 0; i < KTFS_BLKSZ/4 && !inserted; i++) {
                if (cache_get_block(cache, (indirect_numbers1[i] + db0)*512, (void**)&cache_p3)) {
                    cache_release_block(cache, indirect_numbers1, 0);
                    cache_release_block(cache, double_indirect_numbers, 0);
                    return -EINVAL;
                }

                char *cur = cache_p3;
                for (int j = 0; j < KTFS_BLKSZ; j += 16) {
                    cur_ktfs = (struct ktfs_dir_entry*)(&cur[j]);
                    if (cur_ktfs->inode == 0) {
                        // kprintf("insert dind0: k=%d i=%d slot=%d\n", k, i, j / 16);

                        strncpy(cur_ktfs->name, name,KTFS_MAX_FILENAME_LEN + 1);
                        cur_ktfs->inode = new_inode;
                        cache_release_block(cache, cache_p3, 1);
                        cache_release_block(cache, indirect_numbers1, 0);
                        cache_release_block(cache, double_indirect_numbers, 0);
                        root.size += sizeof(struct ktfs_dir_entry);
                        inserted = 1;
                        break;
                    }
                }

                if (!inserted){
                    cache_release_block(cache, cache_p3, 0);}
            }

            if (!inserted){
                cache_release_block(cache, indirect_numbers1, 0);
            }
        }

        if (!inserted){
            cache_release_block(cache, double_indirect_numbers, 0);
        }
    }

    //dindirect 1
    if (!inserted) {
        if (cache_get_block(cache, (root.dindirect[1] + db0) * 512,(void**)&double_indirect_numbers1)){
            return -EINVAL;
        }

        for (int k = 0; k < KTFS_BLKSZ/4 && !inserted; k++) {
            if (cache_get_block(cache, (double_indirect_numbers1[k] + db0)*512,(void**)&indirect_numbers2)) {
                cache_release_block(cache, double_indirect_numbers1, 0);
                return -EINVAL;
            }

            for (int i = 0; i < KTFS_BLKSZ/4 && !inserted; i++) {
                if (cache_get_block(cache, (indirect_numbers2[i] + db0)*512,(void**)&cache_p4)) {
                    cache_release_block(cache, indirect_numbers2, 0);
                    cache_release_block(cache, double_indirect_numbers1, 0);
                    return -EINVAL;
                }

                char *cur = cache_p4;

                for (int j = 0; j < KTFS_BLKSZ; j += 16) {
                    cur_ktfs = (struct ktfs_dir_entry*)(&cur[j]);
                    if (cur_ktfs->inode == 0) {
                        // kprintf("insert dind1: k=%d i=%d slot=%d\n",k, i, j / 16);

                        strncpy(cur_ktfs->name, name,KTFS_MAX_FILENAME_LEN + 1);
                        cur_ktfs->inode = new_inode;
                        cache_release_block(cache, cache_p4, 1);
                        cache_release_block(cache, indirect_numbers2, 0);
                        cache_release_block(cache, double_indirect_numbers1, 0);
                        root.size += sizeof(struct ktfs_dir_entry);
                        inserted = 1;
                        break;
                    }
                }

                if (!inserted){
                    cache_release_block(cache, cache_p4, 0);
                }
            }

            if (!inserted){
                cache_release_block(cache, indirect_numbers2, 0);
            }
        }

        if (!inserted){
            cache_release_block(cache, double_indirect_numbers1, 0);
        }
    }

    if (!inserted){
        return -EINVAL;
    }

    // kprintf("end insert\n");
 // write updated root inode back into disk
    if (cache_get_block(cache,(((superblock->root_directory_inode)/16)+ib0)*512,(void**)&root_dir_inode)){
        return -EINVAL;
    }
    arr = (struct ktfs_inode*)root_dir_inode; // get inode block
    arr[(superblock->root_directory_inode)%16] = root; // get index within block, updated with new root values

    cache_release_block(cache, root_dir_inode, 1); // release block back into cache amrk dirty

    // kprintf("root_size_after=%u\n", root.size);
    // kprintf("ktfs_create done\n");
    return 0;
}

/**
 * @brief Deletes a certain file from the file system with the given name
 * @param fs The file system to delete the file from
 * @param name The name of the file to be deleted
 * @return 0 if successful, negative error code if error
 */
int ktfs_delete(struct filesystem* fs, const char* name) {

    if (fs == NULL || name == NULL)
        return -EINVAL;

    size_t n = strlen(name);
    if (n == 0 || n > KTFS_MAX_FILENAME_LEN)
        return -EINVAL;

    struct ktfs_state *state = (void*)fs - offsetof(struct ktfs_state, base);
    struct cache *cache = state->cache;
    struct ktfs_superblock *superblock = &state->s;

    // 1 + K + B   (inode block 0)
    uint32_t ib0 = 1 + superblock->inode_bitmap_block_count + superblock->bitmap_block_count;
    uint32_t db0 = ib0 + superblock->inode_block_count;

    // load root inode
    char *root_dir_inode;
    if (cache_get_block(cache,(((superblock->root_directory_inode)/16) + ib0) * 512,(void**)&root_dir_inode)){
        return -EINVAL;}

    struct ktfs_inode *arr = (struct ktfs_inode*)root_dir_inode;
    struct ktfs_inode root = arr[(superblock->root_directory_inode)%16];

    cache_release_block(cache, root_dir_inode, 0);

    if (root.size == 0)
        return -EINVAL;

    // compute last dentry location
    uint32_t num_dentries = root.size / KTFS_DENSZ;
    uint32_t last_idx = num_dentries - 1;
    uint32_t last_block = last_idx / 32;
    uint32_t last_off = last_idx % 32;

    struct ktfs_dir_entry last_entry;
    struct ktfs_dir_entry empty_entry;
    memset(&empty_entry, 0, sizeof(empty_entry));

    uint32_t last_entry_blocknum = 0;
    uint32_t *indnums;
    char *dind_blk;

    if (last_block < 4) { // blocks[4]
        last_entry_blocknum = root.block[last_block] + db0;

    } else if (last_block < 132) { // indirect
        if (cache_get_block(cache, (root.indirect + db0) * 512,(void**)&indnums)){
            return -EINVAL;
        }
        last_entry_blocknum = indnums[last_block - 4] + db0;
        cache_release_block(cache, indnums, 0);

    } else { // dinderect[0] or [1]
        int j;
        if (last_block >= 4 + 128 + (128 * 128)){
            j = 1;
        }
        else{
            j = 0;
        }

        if (cache_get_block(cache, (root.dindirect[j] + db0) * 512,(void**)&dind_blk)){
            return -EINVAL;
        }

        uint32_t dind_idx  = (last_block - 132) / 128;
        if (dind_idx >= 128){ 
            dind_idx -= 128;}

        if (cache_get_block(cache,((uint32_t*)dind_blk)[dind_idx] + db0,(void**)&indnums)) {
            cache_release_block(cache, dind_blk, 0);
            return -EINVAL;
        }

        uint32_t indir_idx = (last_block - 132) % 128;
        last_entry_blocknum = indnums[indir_idx] + db0;

        cache_release_block(cache, indnums, 0);
        cache_release_block(cache, dind_blk, 0);
    }

    // read last entry
    struct ktfs_dir_entry *last_block_ptr;
    if (cache_get_block(cache, last_entry_blocknum * 512,(void**)&last_block_ptr)){
        return -EINVAL;
    }

    memcpy(&last_entry, &last_block_ptr[last_off], sizeof(struct ktfs_dir_entry));
    cache_release_block(cache, last_block_ptr, 0);

    // search for the dentry with given name

    int found = 0;
    uint32_t remove_inode_num = 0;
    uint32_t found_blocknum = 0;
    uint32_t found_offset = 0;

    struct ktfs_dir_entry *blk;
    char *cache_p;
    //struct ktfs_dir_entry *cur_ktfs;

    // Direct
    for (int i = 0; i < 4 && !found; i++) {
        if (cache_get_block(cache, (root.block[i] + db0) * 512,(void**)&cache_p)){
            return -EINVAL;
        }
        blk = (struct ktfs_dir_entry*)cache_p;
        for (int j = 0; j < 32; j++) {
            if (strcmp(blk[j].name, name) == 0) {
                found = 1;
                remove_inode_num = blk[j].inode;
                found_blocknum = root.block[i] + db0;
                found_offset   = j;
                break;
            }
        }

        if (!found)
            cache_release_block(cache, cache_p, 0);
    }
    // Indirect
    if (!found && root.indirect != 0) {
        uint32_t *indirect_numbers;

        if (cache_get_block(cache, (root.indirect + db0) * 512,(void**)&indirect_numbers)){
            return -EINVAL;
        }

        for (int i = 0; i < 128 && !found; i++) {

            if (cache_get_block(cache, (indirect_numbers[i] + db0) * 512,(void**)&cache_p)) {
                cache_release_block(cache, indirect_numbers, 0);
                return -EINVAL;
            }

            blk = (struct ktfs_dir_entry*)cache_p;

            for (int j = 0; j < 32; j++) {
                if (strcmp(blk[j].name, name) == 0) {
                    found = 1;
                    remove_inode_num = blk[j].inode;
                    found_blocknum = indirect_numbers[i] + db0;
                    found_offset   = j;
                    break;
                }
            }

            if (!found)
                cache_release_block(cache, cache_p, 0);
        }

        cache_release_block(cache, indirect_numbers, 0);
    }

    // dindirect[0] and [1]
    if (!found) {
        for (int j = 0; j < 2 && !found; j++) {
            if (root.dindirect[j] == 0){
                continue;
            }
            uint32_t *dindirect_numbers;
            if (cache_get_block(cache, (root.dindirect[j] + db0) * 512,(void**)&dindirect_numbers)){
                return -EINVAL;
            }
            for (int k = 0; k < 128 && !found; k++) {
                uint32_t *indirect_numbers;
                if (cache_get_block(cache,(dindirect_numbers[k] + db0) * 512,(void**)&indirect_numbers)) {
                    cache_release_block(cache, dindirect_numbers, 0);
                    return -EINVAL;
                }
                for (int i = 0; i < 128 && !found; i++) {
                   if (cache_get_block(cache,(indirect_numbers[i] + db0) * 512,(void**)&cache_p)) {
                        cache_release_block(cache, indirect_numbers, 0);
                        cache_release_block(cache, dindirect_numbers, 0);
                        return -EINVAL;
                    }

                    blk = (struct ktfs_dir_entry*)cache_p;

                    for (int x = 0; x < 32; x++) {
                        if (strcmp(blk[x].name, name) == 0) {
                            found = 1;
                            remove_inode_num = blk[x].inode;
                            found_blocknum = indirect_numbers[i] + db0;
                            found_offset   = x;
                            break;
                        }
                    }
                    if (!found)
                        cache_release_block(cache, cache_p, 0);
                }
                cache_release_block(cache, indirect_numbers, 0);
            }
            cache_release_block(cache, dindirect_numbers, 0);
        }
    }
    if (!found)
        return -ENOENT;
    // overwrite found slot with last_entry
    if (cache_get_block(cache, found_blocknum * 512,(void**)&cache_p)){
        return -EINVAL;
    }

    blk = (struct ktfs_dir_entry*)cache_p;
    memcpy(&blk[found_offset], &last_entry, sizeof(struct ktfs_dir_entry));
    cache_release_block(cache, cache_p, 1);

    // clear the last entry (swap trick)
    if (cache_get_block(cache, last_entry_blocknum * 512,(void**)&last_block_ptr)){
        return -EINVAL;
    }

    memset(&last_block_ptr[last_off], 0, sizeof(struct ktfs_dir_entry));
    cache_release_block(cache, last_block_ptr, 1);

    // free data blocks + flip inode bit in i-bitmap
    // load file's inode
    uint32_t inode_block = remove_inode_num / 16;
    char *inode_block_buf;

    if (cache_get_block(cache, (ib0 + inode_block) * 512,(void**)&inode_block_buf)){
        return -EINVAL;
    }

    struct ktfs_inode *inodes_in_block =(struct ktfs_inode*)inode_block_buf;
    struct ktfs_inode file_inode = inodes_in_block[remove_inode_num % 16];

    cache_release_block(cache, inode_block_buf, 0);

    // build a local ktfs_file wrapper
    struct ktfs_file localktfs;
    struct ktfs_file *kf = &localktfs;
    kf->cache = cache;
    kf->s = *superblock;
    kf->inode = file_inode;
    kf->size = file_inode.size;

    size_t blocks_in_use = kf->size / KTFS_BLKSZ;
    if (kf->size % KTFS_BLKSZ){ // if remainder, then theres an extra data_block in use
        blocks_in_use++;
    }

    size_t blocks_to_remove = blocks_in_use;
    if (blocks_in_use > 0){
        blocks_in_use--; // last index
    }

    for (size_t b = 0; b < blocks_to_remove; b++) {

        if (blocks_in_use < 4) {
            // direct block
            remove_used_data_block(kf, file_inode.block[blocks_in_use]);

        } else if (blocks_in_use < (4 + 128)) {
            // indirect
            uint32_t *indb;
            cache_get_block(cache,(file_inode.indirect + db0) * 512,(void**)&indb);

            remove_used_data_block(kf, indb[blocks_in_use - 4]);

            cache_release_block(cache, indb, 1);

        } else {
            // double-indirect (0 or 1)
            int j;
            if (blocks_in_use >= (4 + 128 + 128*128)){
                j = 1;
            }
            else{
                j = 0;
            }
            uint32_t *dind;
            cache_get_block(cache,(file_inode.dindirect[j] + db0) * 512,(void**)&dind);

            uint32_t d_idx = (blocks_in_use - 132) / 128;
            uint32_t i_idx = (blocks_in_use - 132) % 128;

            uint32_t *indb;
            cache_get_block(cache,(dind[d_idx] + db0) * 512,(void**)&indb);

            remove_used_data_block(kf, indb[i_idx]);

            cache_release_block(cache, indb, 1);
            cache_release_block(cache, dind, 1);
        }

        if (blocks_in_use == 0){
            break;
        }
        blocks_in_use--;
    }

    // clear inode bit in inode bitmap
    remove_used_inode(kf, remove_inode_num);

    // shrink root.size and write back
    if (cache_get_block(cache,(((superblock->root_directory_inode)/16) + ib0) * 512,(void**)&root_dir_inode)){
        return -EINVAL;
    }

    arr = (struct ktfs_inode*)root_dir_inode;
    struct ktfs_inode *root_ptr =&arr[(superblock->root_directory_inode)%16];

    root_ptr->size -= KTFS_DENSZ;

    cache_release_block(cache, root_dir_inode, 1);

    return 0;
}

/**
 * @brief Given a file io object, a specific command, and possibly some arguments, execute the
 * corresponding functions
 * @details Any commands such as (FCNTL_GETEND, FCNTL_GETPOS, ...) should pass back through the arg
 * variable. Do not directly return the value.
 * @details FCNTL_GETEND should pass back the size of the file in bytes through the arg variable.
 * @details FCNTL_SETEND should set the size of the file to the value passed in through arg.
 * @details FCNTL_GETPOS should pass back the current position of the file pointer in bytes through
 * the arg variable.
 * @details FCNTL_SETPOS should set the current position of the file pointer to the value passed in
 * through arg.ktfs_inf
 * @param uio the uio object of the file to perform the control function
 * @param cmd the operation to execute. KTFS should support FCNTL_GETEND, FCNTL_SETEND (CP2),
 * FCNTL_GETPOS, FCNTL_SETPOS.
 * @param arg the argument to pass in, may be different for different control functions
 * @return 0 if successful, negative error code if error
 */

int remove_used_inode(struct ktfs_file *kf, int i_num){
    // kprintf("here is i num %d", i_num);
    char* buf_;
    uint8_t inode_bitmap = 1;
    inode_bitmap += i_num/(512*8);
    if(cache_get_block(kf->cache, inode_bitmap*(512), (void**)&buf_)){
        return -EINVAL;
    }
    i_num %= 512*8;
    int idx = i_num / 8;
    uint8_t val = (uint8_t)i_num;
    // kprintf("\n here is the num before: %d\n", buf_[idx]);
    buf_[idx] &= ~(1<<(val%8));
    // kprintf("here is the num after: %d\n", buf_[idx]);
    cache_release_block(kf->cache, buf_, 1);
    return 0;
}

int get_free_inode_block(struct ktfs_file *kf){
    char* buf;
    uint8_t inode_bitmap = 1;
    int bitmap_ptr = 0;
    uint32_t offset = 0;
    if(cache_get_block(kf->cache, inode_bitmap*(512), (void**)&buf)){
        return -EINVAL;
    }
    while(buf[bitmap_ptr/8] & ((1) << (bitmap_ptr%8))){
        bitmap_ptr += 1;
        if(bitmap_ptr == KTFS_BLKSZ*8){//check for end of bitmap blocks
            cache_release_block(kf->cache, buf, 0);
            offset += 1;
            bitmap_ptr = 0;
            if(cache_get_block(kf->cache, (inode_bitmap+offset)*(512), (void**)&buf)){
                return -EINVAL;
            }
        }
    }
    int idx = bitmap_ptr/8;
    buf[idx] |= (1<<(bitmap_ptr%8));
    cache_release_block(kf->cache, buf, 1);
    //kprintf("here is bitmapptr: %d\n", bitmap_ptr);
    return (offset*512*8) + bitmap_ptr;
}

//worry about case of the file not being able to fit or case of not enough memory
int get_free_data_block(struct ktfs_file *kf){
    char * buf;
    uint8_t bb0 = 1 + kf->s.inode_bitmap_block_count;
    // kprintf("here is bb0 %d\n", bb0);
    uint8_t offset = 0;
    int bitmap_ptr = 0;
    cache_get_block(kf->cache, bb0*(512), (void**)&buf);
    while(buf[bitmap_ptr/8] & ((1) << (bitmap_ptr%8))){
        bitmap_ptr += 1;
        if(bitmap_ptr == KTFS_BLKSZ*8){//check for end of bitmap blocks
            cache_release_block(kf->cache, buf, 0);
            offset += 1;
            bitmap_ptr = 0;
            if(cache_get_block(kf->cache, (bb0+offset)*(512), (void**)&buf)){
                return -EINVAL;
            }
        }
    }
    int idx = bitmap_ptr/8;
    buf[idx] |= (1<<(bitmap_ptr%8));
    cache_release_block(kf->cache, buf, 1);
    return (offset*512*8) + bitmap_ptr;
}

int remove_used_data_block(struct ktfs_file *kf, int db_num){
    uint32_t ib0 = 1 + kf->s.inode_bitmap_block_count + kf->s.bitmap_block_count;
    uint32_t db0 = ib0 + kf->s.inode_block_count; // 1 + k + b + n (1 + last inode)
    char* data_buf;
    if(cache_get_block(kf->cache, (db0+db_num)*512, (void**)&data_buf)){
        return -EINVAL;
    }
    memset(data_buf, 0, 512);
    cache_release_block(kf->cache, data_buf, 1);
    
    char* buf_;
    uint8_t bb0 = 1 + kf->s.inode_bitmap_block_count;
    bb0 += db_num/(512*8);
    if(cache_get_block(kf->cache, bb0*(512), (void**)&buf_)){
        return -EINVAL;
    }

    // kprintf("here is the db: %d\n", db_num);

    db_num %= 512*8;
    int idx = db_num / 8;
    uint8_t val = (uint8_t)db_num;
    // kprintf("\n here is the num before: %d\n", buf_[idx]);
    buf_[idx] &= ~(1<<(val%8));
    // kprintf("here is the num after: %d\n", buf_[idx]);
    cache_release_block(kf->cache, buf_, 1);
    return 0;
}

int ktfs_cntl(struct uio* uio, int cmd, void* arg) {
    // FIXME
    if (!uio)
        return -EINVAL;

    struct ktfs_file *kf = (void *)uio + 32;

    if (cmd == FCNTL_GETEND){
        if (!arg)
            return -EINVAL;
        *(unsigned long long *)arg = (unsigned long long)kf->size;
        return 0;
    }

    else if (cmd == FCNTL_SETEND){
        if (!arg)
            return -EINVAL;
        unsigned long long true_arg = *(unsigned long long *)arg;
        // kprintf("inode size set to %llu\n", kf->inode.size);
        // kprintf("inode size set to %llu\n", kf->size);
        if((true_arg <= (unsigned long long)kf->size)){
            return -EINVAL; //should return error code here
        }

        struct ktfs_inode* inode = &kf->inode;
        inode->size = (unsigned long long)true_arg;

        //kprintf("inode size set to %llu\n", kf->inode.size);

        uint32_t ib0 = 1 + kf->s.inode_bitmap_block_count + kf->s.bitmap_block_count;
        uint32_t db0 = ib0 + kf->s.inode_block_count; // 1 + k + b + n (1 + last inode)

        size_t blocks_in_use = kf->size/KTFS_BLKSZ;
        if(kf->size%KTFS_BLKSZ){
            blocks_in_use += 1;
        }

        kf->size = true_arg;

        size_t blocks_needed = (unsigned long long)true_arg/KTFS_BLKSZ;
        if((unsigned long long)true_arg%KTFS_BLKSZ){
            blocks_needed += 1;
        }

        size_t blocks_to_add = blocks_needed-blocks_in_use;

        uint32_t new_blocks[blocks_to_add];

        for(int i = 0; i < blocks_to_add; i++){
            new_blocks[i] = (uint32_t)get_free_data_block(kf);
           // kprintf("new datablock is %d\n", new_blocks[i]);
        }

        for(int i = 0; i < blocks_to_add; i++){
            if(blocks_in_use < 4){
                inode->block[blocks_in_use] = new_blocks[i];
            }else if(blocks_in_use < 4+(512/4)){
                if(blocks_in_use == 4){
                    inode->indirect = get_free_data_block(kf);
                }
                char* indirect_data_block;
                if(cache_get_block(kf->cache, (db0+inode->indirect)*(512), (void**)&indirect_data_block)){
                    return -EINVAL;
                }
                indirect_data_block[blocks_in_use-4] = new_blocks[i];
                cache_release_block(kf->cache, indirect_data_block, 0);
            }else{
                if(blocks_in_use == 132){
                    inode->dindirect[0] = get_free_data_block(kf);
                }else if(blocks_in_use == (4+128+(128*128))){
                    inode->dindirect[1] = get_free_data_block(kf);
                }
                int j = 0;
                if(blocks_in_use >= 4+128+(128*128)){
                    j = 1;
                }
                char* double_indirect_data_block;
                if(cache_get_block(kf->cache, (db0+inode->dindirect[j])*(512), (void**)&double_indirect_data_block)){
                    return -EINVAL;
                }
                uint32_t indirect_idx = (blocks_in_use - 132)%128;
                uint32_t dindirect_idx = (blocks_in_use - 132)/128;
                if(dindirect_idx >= 128){
                    dindirect_idx -= 128;
                }
                if(indirect_idx==0){
                    double_indirect_data_block[dindirect_idx] = get_free_data_block(kf);
                }
                char* indirect_data_block;
                if(cache_get_block(kf->cache, (double_indirect_data_block[dindirect_idx]+db0)*(512), (void**)&indirect_data_block)){
                    return -EINVAL;
                }
                indirect_data_block[indirect_idx] = new_blocks[i];
                cache_release_block(kf->cache, indirect_data_block, 0);
                cache_release_block(kf->cache, double_indirect_data_block, 0);
            }
            blocks_in_use+=1;
        }
        return 0;
    }

    else if (cmd == FCNTL_GETPOS){
        if (!arg)
            return -EINVAL;
        *(unsigned long long *)arg = (unsigned long long)kf->pos;
        return 0;
    }

    else if (cmd == FCNTL_SETPOS){
        if (!arg)
            return -EINVAL;
        uint64_t p = *(uint64_t *)arg;
        if (p > kf->size)//change
            return -EINVAL;
        kf->pos = p;
        return 0;
    }

    return -ENOTSUP;
}

/**
 * @brief Flushes the cache to the backing device
 * @return 0 if flush successful, negative error code if error
 */
void ktfs_flush(struct filesystem* fs) {
    // FIXME
    if (!fs)
        return;

    struct ktfs_state* state = (struct ktfs_state*)fs;
    if (!state || !state->cache)
        return;

    cache_flush(state->cache);
}

/**
 * @brief Closes the listing device represented by the uio pointer
 * @param uio The uio pointer of ls
 * @return None
 */
void ktfs_listing_close(struct uio* uio) {
    // FIXME
    if (!uio){
        return;
    }
    struct ktfs_listing *list = (struct ktfs_listing *)uio;
    kfree(list);
}

/**
 * @brief Reads all of the files names in the file system using ls and copies them into the
 * providied buffer
 * @param uio The uio pointer of ls
 * @param buf The buffer to copy the file names to
 * @param bufsz The size of the buffer
 * @return The size written to the buffer
 */
long ktfs_listing_read(struct uio* uio, void* buf, unsigned long bufsz) {
    // FIXME
    struct ktfs_listing *list = (struct ktfs_listing *)uio;
    if (!list || !buf || bufsz == 0){
        return -EINVAL;
    }

    struct cache *cache = list->cache;
    struct ktfs_superblock *superblock = list->s;

    uint64_t idx = list->idx;

    uint32_t ib0 = 1 + superblock->inode_bitmap_block_count + superblock->bitmap_block_count; // idx of first inode table block and first data blcok
    uint32_t db0 = ib0 + superblock->inode_block_count;

    //kprintf("ib0=%u db0=%u root_inode=%u\n",ib0, db0, superblock->root_directory_inode);

    char *root_dir_inode; // load root directory inode
    if (cache_get_block(cache,(((superblock->root_directory_inode)/16)+ib0)*512,(void**)&root_dir_inode)){
        return -EINVAL;
    }

    struct ktfs_inode *arr = (struct ktfs_inode*)root_dir_inode;
    struct ktfs_inode root = arr[(superblock->root_directory_inode) % 16];
    

    //kprintf("root_size_before=%u\n", root.size);

    struct ktfs_dir_entry *cur_ktfs;

    cache_release_block(cache, root_dir_inode, 0);

    char *cache_p1, *cache_p2, *cache_p3, *cache_p4; // declare traversal pointers (just like open just decalred everything here)
    uint32_t *indirect_numbers, *indirect_numbers1, *indirect_numbers2;
    uint32_t *double_indirect_numbers, *double_indirect_numbers1;

    uint64_t count = 0;
    size_t len;

    uint32_t num_dentries = root.size / KTFS_DENSZ;

    for (int i = 0; i < 4; i++) {

        if (cache_get_block(cache, (root.block[i] + db0) * 512, (void**)&cache_p1)){
            return -EINVAL;
        }
        char *cur = cache_p1;
        for (int j = 0; j < KTFS_BLKSZ; j += 16) {
            if (count >= num_dentries){
                cache_release_block(cache, cache_p1, 0);
                return 0;
            }
            cur_ktfs = (struct ktfs_dir_entry*)(&cur[j]);
            // // if (cur_ktfs->inode != 0) {
            // //     kprintf("dentry before: inode=%u name=%s\n",cur_ktfs->inode, cur_ktfs->name);
            // // }
            // if (strcmp(cur_ktfs->name, name) == 0) {
            //     cache_release_block(cache, cache_p1, 0);
            //     return -EINVAL;
            if (cur_ktfs->inode == 0){
                continue;
            }
            if (count == idx){
                len = strlen(cur_ktfs->name);
                if (len > bufsz){
                    len = bufsz;
                }
                strncpy(buf, cur_ktfs->name, len);
                list->idx++;

                cache_release_block(cache,cache_p1, 0);
                return (long)len;
            }
            count++;
        }
        cache_release_block(cache, cache_p1, 0);
    }

    //indirect
    if (cache_get_block(cache, (root.indirect + db0) * 512,(void**)&indirect_numbers)){
        return -EINVAL;
    }
    for (int i = 0; i < KTFS_BLKSZ/4; i++) {
        if (indirect_numbers[i] == 0) // no block so skip
            continue;

        if (cache_get_block(cache, (indirect_numbers[i] + db0) * 512,(void**)&cache_p2)) { // if tehres a blcok load the data
            cache_release_block(cache, indirect_numbers, 0);
            return -EINVAL;
        }

        char *cur = cache_p2;

        for (int j = 0; j < KTFS_BLKSZ; j += 16) {
            if (count >= num_dentries) {
                cache_release_block(cache, cache_p2, 0);
                cache_release_block(cache, indirect_numbers, 0);
                return 0;
            }
            cur_ktfs = (struct ktfs_dir_entry*)(&cur[j]);
            // // if (cur_ktfs->inode != 0) {
            // //     kprintf("dentry before: inode=%u name=%s\n",cur_ktfs->inode, cur_ktfs->name);
            // // }
            // if (strcmp(cur_ktfs->name, name) == 0) {
            //     cache_release_block(cache, cache_p1, 0);
            //     return -EINVAL;
            if (cur_ktfs->inode == 0){
                continue;
            }
            if (count == idx){
                len = strlen(cur_ktfs->name);
                if (len > bufsz){
                    len = bufsz;
                }
                strncpy(buf, cur_ktfs->name, len);
                list->idx++;

                cache_release_block(cache, cache_p2, 0);
                cache_release_block(cache, indirect_numbers, 0);
                return (long)len;
            }
            count++;
        }
        cache_release_block(cache, cache_p2, 0);
    }
    cache_release_block(cache, indirect_numbers, 0);

    // double i [0]
    if (cache_get_block(cache, (root.dindirect[0] + db0) * 512,(void**)&double_indirect_numbers)){
        return -EINVAL;
    }

    for (int k = 0; k < KTFS_BLKSZ/4; k++) {
        if (double_indirect_numbers[k] == 0) // skip unused
            continue;

        if (cache_get_block(cache, (double_indirect_numbers[k] + db0) * 512,(void**)&indirect_numbers1)) {
            cache_release_block(cache, double_indirect_numbers, 0);
            return -EINVAL;
        }

        for (int i = 0; i < KTFS_BLKSZ/4; i++) {
            if (indirect_numbers1[i] == 0)
                continue;

            if (cache_get_block(cache, (indirect_numbers1[i] + db0) * 512,(void**)&cache_p3)) {
                cache_release_block(cache, indirect_numbers1, 0);
                cache_release_block(cache, double_indirect_numbers, 0);
                return -EINVAL;
            }

            char *cur = cache_p3;

        for (int j = 0; j < KTFS_BLKSZ; j += 16) {
                if (count >= num_dentries) {
                    cache_release_block(cache, cache_p3, 0);
                    cache_release_block(cache, indirect_numbers1, 0);
                    cache_release_block(cache, double_indirect_numbers, 0);
                    return 0;
                }
            cur_ktfs = (struct ktfs_dir_entry*)(&cur[j]);
            // // if (cur_ktfs->inode != 0) {
            // //     kprintf("dentry before: inode=%u name=%s\n",cur_ktfs->inode, cur_ktfs->name);
            // // }
            // if (strcmp(cur_ktfs->name, name) == 0) {
            //     cache_release_block(cache, cache_p1, 0);
            //     return -EINVAL;
            if (cur_ktfs->inode == 0){
                continue;
            }
            if (count == idx){
                len = strlen(cur_ktfs->name);
                if (len > bufsz){
                    len = bufsz;
                }
                strncpy(buf, cur_ktfs->name, len);
                list->idx++;

                cache_release_block(cache, cache_p3, 0);
                cache_release_block(cache, indirect_numbers1, 0);
                cache_release_block(cache, double_indirect_numbers, 0);
                return (long)len;
            }
            count++;
        }
        cache_release_block(cache, cache_p3, 0);
        }

        cache_release_block(cache, indirect_numbers1, 0);
    }

    cache_release_block(cache, double_indirect_numbers, 0);

    // double i [1] // same logic as double i [0]
    if (cache_get_block(cache, (root.dindirect[1] + db0) * 512,(void**)&double_indirect_numbers1)){
        return -EINVAL;
    }

    for (int k = 0; k < KTFS_BLKSZ/4; k++) {
        if (double_indirect_numbers1[k] == 0)
            continue;
        if (cache_get_block(cache, (double_indirect_numbers1[k] + db0) * 512,(void**)&indirect_numbers2)) {
            cache_release_block(cache, double_indirect_numbers1, 0);
            return -EINVAL;
        }

        for (int i = 0; i < KTFS_BLKSZ/4; i++) {
            if (indirect_numbers2[i] == 0)
                continue;

            if (cache_get_block(cache, (indirect_numbers2[i] + db0) * 512,(void**)&cache_p4)) {
                cache_release_block(cache, indirect_numbers2, 0);
                cache_release_block(cache, double_indirect_numbers1, 0);
                return -EINVAL;
            }

            char *cur = cache_p4;
        for (int j = 0; j < KTFS_BLKSZ; j += 16) {
                if (count >= num_dentries) {
                    cache_release_block(cache, cache_p4, 0);
                    cache_release_block(cache, indirect_numbers2, 0);
                    cache_release_block(cache, double_indirect_numbers1, 0);
                    return 0;
                }
            cur_ktfs = (struct ktfs_dir_entry*)(&cur[j]);
            // // if (cur_ktfs->inode != 0) {
            // //     kprintf("dentry before: inode=%u name=%s\n",cur_ktfs->inode, cur_ktfs->name);
            // // }
            // if (strcmp(cur_ktfs->name, name) == 0) {
            //     cache_release_block(cache, cache_p1, 0);
            //     return -EINVAL;
            if (cur_ktfs->inode == 0){
                continue;
            }
            if (count == idx){
                len = strlen(cur_ktfs->name);
                if (len > bufsz){
                    len = bufsz;
                }
                strncpy(buf, cur_ktfs->name, len);
                list->idx++;

                cache_release_block(cache, cache_p4, 0);
                cache_release_block(cache, indirect_numbers2, 0);
                cache_release_block(cache, double_indirect_numbers1, 0);
                return (long)len;
            }
            count++;
        }

            cache_release_block(cache, cache_p4, 0);
        }

        cache_release_block(cache, indirect_numbers2, 0);
    }

    cache_release_block(cache, double_indirect_numbers1, 0);

    return 0;
}