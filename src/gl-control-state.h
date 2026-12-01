/* Only control flow is mirrored. Geometry, colors and all rendering stay in
 * native display lists. Shared definitions are resolved when a list executes. */
@class DirectGLLists;
@interface DirectGLCode : NSObject {
@public
    uint32_t *words;
    size_t length,capacity;
}
@property(nonatomic,weak) DirectGLLists *owner;
@end
@interface DirectGLList : NSObject
@property(nonatomic,strong) DirectGLCode *code;
@property(nonatomic) unsigned compilers;
@end
@implementation DirectGLList
@end
@interface DirectGLLists : NSObject
@property(nonatomic,strong) NSMutableDictionary<NSNumber *,DirectGLList *> *entries;
@property(nonatomic) size_t bytes;
@end
@implementation DirectGLLists
@end
@implementation DirectGLCode
- (void)dealloc { self.owner.bytes-=capacity*sizeof(uint32_t);free(words); }
@end
struct direct_list_attrib { GLuint base; bool saved; };
@interface DirectGLControl : NSObject {
@public
    bool inside,unchecked_commit;
    GLuint list,mode,base;
    unsigned depth,stack_limit,nesting_limit;
    struct direct_list_attrib *stack;
}
@property(nonatomic,strong) DirectGLLists *shared;
@property(nonatomic,strong) DirectGLCode *pending;
@property(nonatomic,strong) DirectGLList *target;
@end
@implementation DirectGLControl
- (void)dealloc
{
    if(_target) {
        _target.compilers--;
        if(!_target.compilers&&!_target.code&&_shared.entries[@(list)]==_target)
            [_shared.entries removeObjectForKey:@(list)];
    }
    free(stack);
}
@end
