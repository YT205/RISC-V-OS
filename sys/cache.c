/*! @file cache.c‌‌‍‍‌‍⁠‌‌​‌‌‌⁠‍‌‌​⁠‍‌‌‌‍​⁠‍‌‌‍⁠​‌‌‍‌​⁠​‍‌‌‌‌‌⁠‍‍‌​⁠⁠‌‌‌​‌​‌‍‌‍‌‍‌‌‍‍​⁠​⁠‌​‍‍‌⁠‌‍‌‍‌​‌‌‍​‌​​‍‌‍‌‍‌​⁠‍‌‍‍‍‌​​‌​⁠⁠‌
    @brief Block cache for a storage device.
    @copyright Copyright (c) 2024-2025 University of Illinois

*/

#ifdef CACHE_TRACE
#define TRACE
#endif

#ifdef CACHE_DEBUG
#define DEBUG
#endif

#include "cache.h"

#include "conf.h"
#include "console.h"
#include "device.h"
#include "devimpl.h"
#include "error.h"
#include "heap.h"
#include "memory.h"
#include "misc.h"
#include "string.h"
#include "thread.h"


// INTERNAL TYPE DEFINITIONS
//

struct cache{
    struct cacheNode* start;
    struct cacheNode* end;
    int max_length;
    int cache_len;
    struct storage* cache_storage;
    struct lock lock;
};
struct cacheNode {
    struct cacheNode* next;
    struct cacheNode* prev;
    uint8_t data[512];
    char dirty;
    int position;
};

int remove_node(unsigned long long pos, struct cache* cache){
    struct cacheNode* cur = get_block_pos(cache, pos);
    if(cache == NULL || cur == NULL){
        return -ENOTSUP;
    }

    if(cur == cache->start){
        cache->start = cache->start->next;
        if(cache->start != NULL){
            cache->start->prev = NULL;
        }
    }
    else if(cur == cache->end){
        cache->end = cache->end->prev;
        cache->end->next = NULL;
    }else{
        struct cacheNode* prevNode = cur->prev;
        struct cacheNode* nxtNode = cur->next;
        prevNode->next = nxtNode;
        nxtNode->prev = prevNode;
    }
    kfree(cur);
    cache->cache_len -= 1;
    return 0;
}

int add_node(struct cache* cache, void** pptr, unsigned long long pos){
    if(cache->cache_len == 0){
        cache->start = kcalloc(1, sizeof(struct cacheNode));
        cache->start->next = NULL;
        cache->start->prev = NULL;
        cache->end = cache->start;
    }else{
        cache->end->next = kcalloc(1, sizeof(struct cacheNode));
        struct cacheNode* prev_end = cache->end;
        cache->end = cache->end->next;
        cache->end->next = NULL;
        cache->end->prev = prev_end;
        prev_end->next = cache->end;
    }
    cache->end->dirty = 0;
    cache->cache_storage->intf->fetch(cache->cache_storage, pos, cache->end->data, 512);
    *pptr = cache->end->data;
    cache->end->position = pos;
    cache->cache_len += 1;

    if(cache->cache_len > cache->max_length){
        if(cache->start->dirty == 1){
            cache->cache_storage->intf->store(cache->cache_storage, cache->start->position, cache->start->data, 512);
        }
        remove_node(cache->start->position, cache);
    }
    return 0;
}

struct cacheNode* get_block_pos(struct cache* cache, unsigned long long pos){
    struct cacheNode* cur = cache->start;
    while(cur != NULL){
        if(cur->position == pos){
            break;
        }
        cur = cur->next;
    }
    return cur;
}

/**
 * @brief Creates/initializes a cache with the passed backing storage device (disk) and makes it
 * available through cptr.
 * @param disk Pointer to the backing storage device.
 * @param cptr Pointer to the cache to create.
 * @return 0 on success, negative error code if error
 */
int create_cache(struct storage* disk, struct cache** cptr) {
    // FIXME
    if (disk == NULL || cptr == NULL){
        return -ENOTSUP;
    }

    (*cptr) = kcalloc(sizeof(struct cache), 1);
    if (*cptr == NULL){
        // kprintf("failed in create cahce right\n");
        return -ENOTSUP;
    }
    (*cptr)->cache_storage = disk;
    (*cptr)->max_length = 64;
    (*cptr)->cache_len = 0;
    (*cptr)->end = NULL;
    (*cptr)->start = NULL;
    lock_init(&(*cptr)->lock);
    if(cptr == NULL){
        return -ENOTSUP;
    }
    return 0;
}

/**
 * @brief Reads a CACHE_BLKSZ sized block from the backing interface into the cache.
 * @param cache Pointer to the cache.
 * @param pos Position in the backing storage device. Must be aligned to a multiple of the block
 * size of the backing interface.
 * @param pptr Pointer to the block pointer read from the cache. Assume that CACHE_BLKSZ will always
 * be equal to the block size of the storage disk. Any replacement policy is permitted, as long as
 * your design meets the above specifications.
 * @return 0 on success, negative error code if error
 */
int cache_get_block(struct cache* cache, unsigned long long pos, void** pptr) {
    // FIXME
    // kprintf("start of cache get block\n");
    // kprintf("\n\nINTERFACE: %x\n\n", cache->cache_storage->intf);

    if(pos % 512 != 0){
        return -ENOTSUP;
    }
    if(cache == NULL || pptr == NULL){
        return -ENOTSUP;
    }
    lock_acquire(&cache->lock);
    struct cacheNode* check = get_block_pos(cache, pos);

    if(check == NULL){
        add_node(cache, pptr, pos);
    }else{
        (*pptr) = check->data;
    }
    // lock_release(&cache->lock);
    // kprintf("Cache Num Blocks: %d\n", cache->cache_len);
    return 0;
}

/**
 * @brief Releases a block previously obtained from cache_get_block().
 * @param cache Pointer to the cache.
 * @param pblk Pointer to a block that was made available in cache_get_block() (which means that
 * pblk == *pptr for some pptr).
 * @param dirty Indicates whether the block has been modified (1) or not (0). If dirty == 1, the
 * block has been written to. If dirty == 0, the block has not been written to.
 * @return 0 on success, negative error code if error
 */
void cache_release_block(struct cache* cache, void* pblk, int dirty) {
    // FIXME
    if(pblk == NULL){
        return;
    }
    // lock_acquire(&cache->lock);
    struct cacheNode* ptr = cache->start;
    while(ptr != NULL){
        if(ptr->data == pblk){
            ptr->dirty = dirty;
            // kprintf("Released Block at position: %d\n", ptr->position);
            break;
        }
        ptr = ptr->next;
    }
    lock_release(&cache->lock);
}

/**
 * @brief Flushes the cache to the backing device
 * @param cache Pointer to the cache to flush
 * @return 0 on success, error code if error
 */
int cache_flush(struct cache* cache) {
    // FIXME
    while(cache->cache_len > 0){
        if(cache->start->dirty == 1){
            cache->cache_storage->intf->store(cache->cache_storage, cache->start->position, cache->start->data, 512);
        }
        remove_node(cache->start->position, cache);
        // kprintf("Cache Num Blocks: %d\n", cache->cache_len);
    }
    return 0;
}
