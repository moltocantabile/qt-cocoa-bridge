/* One bounded XID namespace for every client resource type. Never recycle an
 * ID while an old native packet or retained object can still name it. */
#ifndef GV_DIRECT_RESOURCE_ID_H
#define GV_DIRECT_RESOURCE_ID_H
#include <stdint.h>
#include <stdatomic.h>

enum { GV_XID_BASE=0x10000000, GV_XID_LAST=0x1fffffff,
       GV_XID_CLIENT_BITS=19,GV_XID_CLIENT_SIZE=1u<<GV_XID_CLIENT_BITS,
       GV_XID_CLIENT_MASK=GV_XID_CLIENT_SIZE-1,
       GV_XID_CLIENT_COUNT=(GV_XID_LAST-GV_XID_BASE+1)/GV_XID_CLIENT_SIZE };
struct gv_id_pool { _Atomic uint32_t next; };

static inline uint32_t gv_id_reserve_through(struct gv_id_pool *pool,uint32_t count,uint32_t last)
{
    if(!count||last>GV_XID_LAST)return 0;
    uint32_t next=atomic_load_explicit(&pool->next,memory_order_relaxed);
    do {
        if(next<GV_XID_BASE||next>last||count>last-next+1)return 0;
    } while(!atomic_compare_exchange_weak_explicit(&pool->next,&next,next+count,
                                                  memory_order_relaxed,memory_order_relaxed));
    return next;
}
static inline uint32_t gv_id_reserve(struct gv_id_pool *pool,uint32_t count)
{ return gv_id_reserve_through(pool,count,GV_XID_LAST); }
#endif
