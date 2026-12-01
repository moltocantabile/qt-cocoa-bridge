/* All pasteboard access is serialized on clipboard_queue, outside the native
 * window/GL event loop. Contents are fetched only for explicit read requests. */
#import <CoreServices/CoreServices.h>
#import <ImageIO/ImageIO.h>

static NSString *const clipboard_target_prefix=@"org.qt-cocoa.x11-target.";
static dispatch_queue_t clipboard_queue;
static dispatch_semaphore_t clipboard_requests;

static NSString *clipboard_hex(NSData *data)
{
    static const char digits[]="0123456789abcdef";
    if(data.length>GV_CLIPBOARD_NAME-1)return nil;
    char text[GV_CLIPBOARD_NAME*2];const unsigned char *bytes=data.bytes;
    for(NSUInteger i=0;i<data.length;++i){text[i*2]=digits[bytes[i]>>4];text[i*2+1]=digits[bytes[i]&15];}
    return [[NSString alloc] initWithBytes:text length:data.length*2 encoding:NSASCIIStringEncoding];
}
static NSString *clipboard_unhex(NSString *text)
{
    NSData *bytes=[text dataUsingEncoding:NSASCIIStringEncoding];
    if(!bytes||!bytes.length||bytes.length%2||bytes.length>2*(GV_CLIPBOARD_NAME-1))return nil;
    char decoded[GV_CLIPBOARD_NAME];const unsigned char *p=bytes.bytes;
    for(NSUInteger i=0;i<bytes.length;i+=2) {
        unsigned n=0;
        for(unsigned j=0;j<2;++j){unsigned c=p[i+j];if(c>='0'&&c<='9')c-='0';else if(c>='a'&&c<='f')c-='a'-10;else return nil;n=(n<<4)|c;}
        if(!n)return nil;decoded[i/2]=n;
    }
    return [[NSString alloc] initWithBytes:decoded length:bytes.length/2 encoding:NSUTF8StringEncoding];
}
static NSString *clipboard_string(const char *text,size_t capacity)
{
    size_t length=strnlen(text,capacity);if(!length||length==capacity)return nil;
    return [[NSString alloc] initWithBytes:text length:length encoding:NSUTF8StringEncoding];
}
static NSString *clipboard_uti(NSString *mime)
{
    NSString *opaque=@"application/x-qt-cocoa-pasteboard;type=";
    if([mime hasPrefix:opaque])return clipboard_unhex([mime substringFromIndex:opaque.length]);
    if(![mime containsString:@"/"]||[mime containsString:@";"])return nil;
    return CFBridgingRelease(UTTypeCreatePreferredIdentifierForTag(kUTTagClassMIMEType,(__bridge CFStringRef)mime,NULL));
}
static NSData *clipboard_png(NSData *data)
{
    if(!data||data.length>GV_DIRECT_TRANSFER_LIMIT)return nil;
    CGImageSourceRef source=CGImageSourceCreateWithData((__bridge CFDataRef)data,NULL);if(!source)return nil;
    NSDictionary *properties=CFBridgingRelease(CGImageSourceCopyPropertiesAtIndex(source,0,NULL));
    uint64_t width=[properties[(__bridge NSString *)kCGImagePropertyPixelWidth] unsignedLongLongValue];
    uint64_t height=[properties[(__bridge NSString *)kCGImagePropertyPixelHeight] unsignedLongLongValue];
    if(!width||!height||width>16384||height>16384||width*height>GV_DIRECT_TRANSFER_LIMIT/4){CFRelease(source);return nil;}
    CGImageRef image=CGImageSourceCreateImageAtIndex(source,0,NULL);CFRelease(source);if(!image)return nil;
    NSMutableData *output=[NSMutableData new];
    CGImageDestinationRef destination=CGImageDestinationCreateWithData((__bridge CFMutableDataRef)output,kUTTypePNG,1,NULL);
    bool success=false;
    if(destination){CGImageDestinationAddImage(destination,image,NULL);success=CGImageDestinationFinalize(destination);CFRelease(destination);}
    CGImageRelease(image);return success&&output.length<=GV_DIRECT_TRANSFER_LIMIT ? output:nil;
}

@interface DirectClipboard:NSObject
@property(nonatomic,strong) NSPasteboard *pasteboard;
- (struct gv_direct_reply)respond:(struct gv_direct_request)request payload:(void *)payload;
- (void)poll;
@end
@implementation DirectClipboard {
    NSInteger changeCount;
    uint32_t generation;
    BOOL owned,observed,published;
    NSArray<NSString *> *targets;
    NSArray<NSString *> *observedTypes;
    NSMutableDictionary<NSString *,NSString *> *sources;
    NSMutableDictionary<NSString *,NSData *> *cache;
    NSUInteger cacheBytes;
    NSMutableData *upload;
    uint32_t uploadSize;
}
- (instancetype)init
{
    if((self=[super init])) {
        const char *name=getenv("GVN_DIRECT_PASTEBOARD");
        _pasteboard=name&&*name ? [NSPasteboard pasteboardWithName:@(name)]:NSPasteboard.generalPasteboard;
        changeCount=NSIntegerMin;generation=1;
    }return self;
}
- (void)invalidate
{
    targets=nil;sources=nil;cache=nil;cacheBytes=0;upload=nil;uploadSize=0;published=NO;
}
- (void)poll
{
    NSInteger current=self.pasteboard.changeCount;
    NSArray *types=self.pasteboard.types ?: @[];
    if(current==changeCount&&[types isEqualToArray:observedTypes])return;
    observedTypes=[types copy];
    changeCount=current;owned=NO;[self invalidate];if(!++generation)++generation;
    if(observed) {
        struct gv_direct_event event={.type=GV_DIRECT_CLIPBOARD_CHANGED,.detail=generation};
        dispatch_async(dispatch_get_main_queue(),^{send_native_event(event);});
    }
}
- (BOOL)addTarget:(NSString *)target source:(NSString *)source
{
    if(!target||!source)return YES;
    NSData *name=[target dataUsingEncoding:NSUTF8StringEncoding];
    if(!name.length||name.length>=GV_CLIPBOARD_NAME)return YES;
    if(sources[target])return YES;
    if(sources.count>=GV_CLIPBOARD_TYPES)return NO;
    sources[target]=source;return YES;
}
- (BOOL)loadTargets
{
    if(targets)return YES;
    sources=[NSMutableDictionary new];cache=[NSMutableDictionary new];cacheBytes=0;
    NSArray<NSString *> *types=self.pasteboard.types;
    /* Exact X target metadata takes priority over converted native formats. */
    for(NSString *type in types)if([type hasPrefix:clipboard_target_prefix]) {
        NSString *name=clipboard_unhex([type substringFromIndex:clipboard_target_prefix.length]);
        if(![self addTarget:name source:type])return NO;
    }
    if([types containsObject:NSPasteboardTypeString]) {
        for(NSString *name in @[@"UTF8_STRING",@"text/plain",@"text/plain;charset=utf-8",@"TEXT",@"STRING"])
            if(![self addTarget:name source:NSPasteboardTypeString])return NO;
    }
    if([types containsObject:NSPasteboardTypeFileURL]||[types containsObject:NSPasteboardTypeURL])
        if(![self addTarget:@"text/uri-list" source:@"gv:urls"])return NO;
    if([types containsObject:NSPasteboardTypeTIFF]&&![types containsObject:NSPasteboardTypePNG])
        if(![self addTarget:@"image/png" source:@"gv:png-from-tiff"])return NO;
    for(NSString *type in types) {
        if([type hasPrefix:clipboard_target_prefix]||[type isEqual:NSPasteboardTypeString]||
           [type isEqual:NSPasteboardTypeFileURL]||[type isEqual:NSPasteboardTypeURL])continue;
        NSString *mime=CFBridgingRelease(UTTypeCopyPreferredTagWithClass((__bridge CFStringRef)type,kUTTagClassMIMEType));
        if(!mime)mime=[@"application/x-qt-cocoa-pasteboard;type=" stringByAppendingString:clipboard_hex([type dataUsingEncoding:NSUTF8StringEncoding]) ?: @""];
        if(![self addTarget:mime source:type])return NO;
    }
    if(self.pasteboard.changeCount!=changeCount){[self poll];return NO;}
    targets=[[sources.allKeys sortedArrayUsingSelector:@selector(compare:)] copy];return YES;
}
- (NSData *)entry:(NSString *)target
{
    NSData *existing=cache[target];if(existing)return existing;
    NSString *source=sources[target];if(!source)return nil;
    NSData *content=nil;NSString *type=target;uint32_t format=8;
    if([source hasPrefix:clipboard_target_prefix]) {
        NSData *raw=[self.pasteboard dataForType:source];
        if(raw.length<sizeof(struct gv_clipboard_entry)||raw.length>GV_DIRECT_TRANSFER_LIMIT)return nil;
        struct gv_clipboard_entry header;[raw getBytes:&header length:sizeof(header)];
        NSString *name=clipboard_string(header.target,sizeof(header.target));type=clipboard_string(header.type,sizeof(header.type));
        if(![name isEqual:target]||!type||(header.format!=8&&header.format!=16&&header.format!=32)||
           header.size%(header.format/8)||header.size!=raw.length-sizeof(header))return nil;
        if(self.pasteboard.changeCount!=changeCount){[self poll];return nil;}
        if(cacheBytes>GV_DIRECT_TRANSFER_LIMIT-raw.length)return nil;
        cache[target]=raw;cacheBytes+=raw.length;return raw;
    } else if([source isEqual:NSPasteboardTypeString]) {
        NSString *text=[self.pasteboard stringForType:source];
        content=[text dataUsingEncoding:[target isEqual:@"STRING"] ? NSISOLatin1StringEncoding:NSUTF8StringEncoding allowLossyConversion:[target isEqual:@"STRING"]];
        if([target isEqual:@"TEXT"])type=@"UTF8_STRING";
    } else if([source isEqual:@"gv:urls"]) {
        NSMutableString *list=[NSMutableString new];
        for(NSPasteboardItem *item in self.pasteboard.pasteboardItems) {
            NSString *url=[item stringForType:NSPasteboardTypeFileURL] ?: [item stringForType:NSPasteboardTypeURL];
            if(url){if([url containsString:@"\n"]||[url containsString:@"\r"])return nil;[list appendFormat:@"%@\r\n",url];}
            if([list lengthOfBytesUsingEncoding:NSUTF8StringEncoding]>GV_DIRECT_TRANSFER_LIMIT)return nil;
        }
        content=[list dataUsingEncoding:NSUTF8StringEncoding];
    } else if([source isEqual:@"gv:png-from-tiff"])content=clipboard_png([self.pasteboard dataForType:NSPasteboardTypeTIFF]);
    else content=[self.pasteboard dataForType:source];
    if(self.pasteboard.changeCount!=changeCount){[self poll];return nil;}
    if(!content||content.length>GV_DIRECT_TRANSFER_LIMIT-sizeof(struct gv_clipboard_entry)||
       cacheBytes>GV_DIRECT_TRANSFER_LIMIT-sizeof(struct gv_clipboard_entry)-content.length)return nil;
    struct gv_clipboard_entry header={.format=format,.size=(uint32_t)content.length};
    if(![target getCString:header.target maxLength:sizeof(header.target) encoding:NSUTF8StringEncoding]||
       ![type getCString:header.type maxLength:sizeof(header.type) encoding:NSUTF8StringEncoding])return nil;
    NSMutableData *result=[NSMutableData dataWithBytes:&header length:sizeof(header)];[result appendData:content];
    cache[target]=result;cacheBytes+=result.length;return result;
}
- (BOOL)publish
{
    if(upload.length<sizeof(uint32_t))return NO;
    uint32_t count;[upload getBytes:&count length:sizeof(count)];
    if(count>GV_CLIPBOARD_TYPES)return NO;
    NSUInteger offset=sizeof(count);NSMutableDictionary<NSString *,NSData *> *entries=[NSMutableDictionary new];
    for(uint32_t i=0;i<count;++i) {
        if(upload.length-offset<sizeof(struct gv_clipboard_entry))return NO;
        struct gv_clipboard_entry entry;memcpy(&entry,(const char *)upload.bytes+offset,sizeof(entry));
        NSString *target=clipboard_string(entry.target,sizeof(entry.target)),*type=clipboard_string(entry.type,sizeof(entry.type));
        if(!target||!type||entries[target]||(entry.format!=8&&entry.format!=16&&entry.format!=32)||
           entry.size%(entry.format/8)||entry.size>upload.length-offset-sizeof(entry))return NO;
        entries[target]=[upload subdataWithRange:NSMakeRange(offset,sizeof(entry)+entry.size)];offset+=sizeof(entry)+entry.size;
    }
    if(offset!=upload.length)return NO;
    NSPasteboardItem *item=[NSPasteboardItem new];NSMutableArray *items=[NSMutableArray arrayWithObject:item];
    for(NSString *target in entries) {
        NSData *entry=entries[target];struct gv_clipboard_entry header;[entry getBytes:&header length:sizeof(header)];
        NSString *exact=[clipboard_target_prefix stringByAppendingString:clipboard_hex([target dataUsingEncoding:NSUTF8StringEncoding])];
        if(![item setData:entry forType:exact])return NO;
        if(header.format!=8)continue;
        NSString *uti=clipboard_uti(target);
        if(uti&&![item.types containsObject:uti]) {
            NSData *data=[entry subdataWithRange:NSMakeRange(sizeof(header),header.size)];
            if(![item setData:data forType:uti])return NO;
        }
    }
    for(NSString *target in @[@"UTF8_STRING",@"text/plain;charset=utf-8",@"text/plain",@"STRING"]) {
        NSData *entry=entries[target];if(!entry)continue;
        struct gv_clipboard_entry header;[entry getBytes:&header length:sizeof(header)];if(header.format!=8)continue;
        NSStringEncoding encoding=[target isEqual:@"STRING"] ? NSISOLatin1StringEncoding:NSUTF8StringEncoding;
        NSString *text=[[NSString alloc] initWithBytes:(const char *)entry.bytes+sizeof(header) length:header.size encoding:encoding];
        if(text){if(![item setString:text forType:NSPasteboardTypeString])return NO;break;}
    }
    NSData *uris=entries[@"text/uri-list"];
    if(uris) {
        struct gv_clipboard_entry header;[uris getBytes:&header length:sizeof(header)];
        NSString *list=header.format==8 ? [[NSString alloc] initWithBytes:(const char *)uris.bytes+sizeof(header) length:header.size encoding:NSUTF8StringEncoding]:nil;
        unsigned count=0;
        for(NSString *line in [list componentsSeparatedByCharactersInSet:NSCharacterSet.newlineCharacterSet]) {
            if(!line.length||[line hasPrefix:@"#"])continue;
            NSURL *url=[NSURL URLWithString:line];if(!url.scheme)continue;
            if(++count>4096)return NO;
            NSPasteboardItem *urlItem=count==1 ? item:[NSPasteboardItem new];
            if(![urlItem setString:url.absoluteString forType:url.isFileURL ? NSPasteboardTypeFileURL:NSPasteboardTypeURL])return NO;
            if(count>1)[items addObject:urlItem];
        }
    }
    if(self.pasteboard.changeCount!=changeCount){[self poll];return NO;}
    /* A manager may replace a previously published snapshot with explicitly
     * requested targets. Validate first; never append old pasteboard items. */
    if(published){changeCount=[self.pasteboard clearContents];observedTypes=[self.pasteboard.types copy] ?: @[];}
    BOOL success=count ? [self.pasteboard writeObjects:items]:YES;
    if(success){published=YES;changeCount=self.pasteboard.changeCount;observedTypes=[self.pasteboard.types copy] ?: @[];targets=nil;sources=nil;cache=nil;cacheBytes=0;}
    return success;
}
- (struct gv_direct_reply)respond:(struct gv_direct_request)request payload:(void *)payload
{
    struct gv_direct_reply reply={.magic=GV_DIRECT_MAGIC,.version=GV_DIRECT_VERSION,.success=1};
    [self poll];observed=YES;
    if(request.operation==GV_DIRECT_CLIPBOARD_CLAIM) {
        changeCount=[self.pasteboard clearContents];[self invalidate];owned=request.window_flags==0;
        observedTypes=[self.pasteboard.types copy] ?: @[];
        if(!++generation)++generation;reply.value=generation;return reply;
    }
    if(request.operation==GV_DIRECT_CLIPBOARD_INFO) {
        BOOL available=[self loadTargets];
        /* Ownership remains observable even when this clipboard exceeds the
         * supported metadata bound. Never leave stale guest contents owned. */
        reply.value=generation;reply.numbers[0]=available ? targets.count:0;
        reply.numbers[1]=owned;reply.numbers[2]=available;return reply;
    }
    if(request.shared!=generation){reply.success=0;return reply;}
    if(request.operation==GV_DIRECT_CLIPBOARD_TYPES) {
        if(![self loadTargets]||request.data_bytes!=targets.count*sizeof(struct gv_clipboard_name)){reply.success=0;return reply;}
        struct gv_clipboard_name *names=payload;
        for(NSUInteger i=0;i<targets.count;++i)
            if(![targets[i] getCString:names[i].name maxLength:sizeof(names[i].name) encoding:NSUTF8StringEncoding])reply.success=0;
    } else if(request.operation==GV_DIRECT_CLIPBOARD_READ) {
        if(![self loadTargets]||request.context>=targets.count){reply.success=0;return reply;}
        NSData *entry=[self entry:targets[request.context]];
        if(!entry||generation!=request.shared){reply.success=0;return reply;}
        struct gv_clipboard_entry header;[entry getBytes:&header length:sizeof(header)];
        if(request.x<0||(uint32_t)request.x>header.size||request.data_bytes>header.size-(uint32_t)request.x){reply.success=0;return reply;}
        reply.value=header.size;reply.numbers[0]=header.format;memcpy(reply.text,header.type,sizeof(reply.text));
        if(request.data_bytes)memcpy(payload,(const char *)entry.bytes+sizeof(header)+(uint32_t)request.x,request.data_bytes);
    } else if(request.operation==GV_DIRECT_CLIPBOARD_WRITE) {
        if(!owned||request.x<0||request.width<4||request.width>GV_DIRECT_TRANSFER_LIMIT){reply.success=0;return reply;}
        if(!request.x){upload=[NSMutableData new];uploadSize=request.width;}
        if(!upload||uploadSize!=request.width||(uint32_t)request.x!=upload.length||request.data_bytes>uploadSize-upload.length){reply.success=0;return reply;}
        [upload appendBytes:payload length:request.data_bytes];
        if(upload.length==uploadSize){reply.success=[self publish];upload=nil;uploadSize=0;}
    } else reply.success=0;
    return reply;
}
@end

static DirectClipboard *native_clipboard;
static dispatch_source_t clipboard_observer;
static struct gv_direct_reply clipboard_respond(struct gv_direct_request request,void *payload,int socket_fd)
{
    __block struct gv_direct_reply reply={.magic=GV_DIRECT_MAGIC,.version=GV_DIRECT_VERSION};
    /* Bound retained work while an external promised-data provider is stuck. */
    if(dispatch_semaphore_wait(clipboard_requests,DISPATCH_TIME_NOW)) {
        fprintf(stderr,"gv-direct: native clipboard request capacity exhausted\n");return reply;
    }
    dispatch_sync(clipboard_queue,^{@autoreleasepool {
        /* A different application's promised-data callback can delay this
         * queue. Do not apply queued claims/writes after their client left. */
        char byte;ssize_t count;
        do {count=recv(socket_fd,&byte,1,MSG_PEEK|MSG_DONTWAIT);}while(count<0&&errno==EINTR);
        if(count>=0||(errno!=EAGAIN&&errno!=EWOULDBLOCK)) {
            fprintf(stderr,"gv-direct: abandoned clipboard request skipped\n");return;
        }
        if(!native_clipboard) {
            native_clipboard=[DirectClipboard new];
            clipboard_observer=dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER,0,0,clipboard_queue);
            dispatch_source_set_timer(clipboard_observer,dispatch_time(DISPATCH_TIME_NOW,NSEC_PER_SEC/5),NSEC_PER_SEC/5,NSEC_PER_MSEC*20);
            dispatch_source_set_event_handler(clipboard_observer,^{@autoreleasepool {[native_clipboard poll];}});
            dispatch_resume(clipboard_observer);
        }
        reply=[native_clipboard respond:request payload:payload];
    }});dispatch_semaphore_signal(clipboard_requests);return reply;
}
