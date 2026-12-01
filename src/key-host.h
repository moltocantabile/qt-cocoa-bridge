/* Retain native keys until the guest decides between grab routing and IME. */
@interface DirectKeyOffer : NSObject
@property(nonatomic,strong) NSEvent *event;
@property(nonatomic,strong) NSData *result;
@property(nonatomic) NSUInteger cost;
@property(nonatomic) uint32_t client,generation,time;
@property(nonatomic) BOOL interpreted,consumed,failed;
@end
@implementation DirectKeyOffer
@end
static NSMutableDictionary<NSNumber *,DirectKeyOffer *> *key_offers;
static NSUInteger key_offer_bytes;
static uint32_t next_key_token;
static NSMutableData *key_capture;
static DirectInputView *key_capture_client;
static uint32_t key_capture_time;
static BOOL key_capture_failed,key_capture_command;

static void reset_key_offers(void)
{ [key_offers removeAllObjects];key_offer_bytes=0; }
static BOOL offer_native_key(NSEvent *event,struct gv_direct_event input)
{
    NSUInteger a=[event.characters lengthOfBytesUsingEncoding:NSUTF8StringEncoding];
    NSUInteger b=[event.charactersIgnoringModifiers lengthOfBytesUsingEncoding:NSUTF8StringEncoding];
    if(!key_offers)key_offers=[NSMutableDictionary new];
    NSUInteger cost=512+a+b;
    if(!key_offers||a>GV_DIRECT_TEXT_LIMIT||b>GV_DIRECT_TEXT_LIMIT||
       key_offers.count>=GV_KEY_OFFERS||cost>GV_KEY_BYTES-key_offer_bytes) {
        /* End guest freezes, then preserve this input as a raw key. Existing
         * offers remain valid while the guest drains its queues. */
        if(!send_native_event((struct gv_direct_event){.type=GV_DIRECT_KEY_CAPACITY,.window=input.window,.time=input.time}))return NO;
        return send_native_event(input);
    }
    uint32_t token;
    do {token=++next_key_token;if(!token)token=++next_key_token;}while(key_offers[@(token)]);
    DirectKeyOffer *offer=[DirectKeyOffer new];
    if(!offer)return close_event_channel("could not retain native key");
    offer.event=event;offer.cost=cost;offer.time=input.time;key_offers[@(token)]=offer;key_offer_bytes+=cost;
    input.width|=GV_DIRECT_KEY_OFFER;input.x=(int32_t)token;
    if(send_native_event(input))return YES;
    if(key_offers[@(token)]){key_offer_bytes-=cost;[key_offers removeObjectForKey:@(token)];}
    return NO;
}
static BOOL capture_key_text(DirectInputView *client,struct gv_direct_event event,NSData *bytes,BOOL *success)
{
    if(client!=key_capture_client)return NO;
    *success=NO;NSUInteger size=sizeof(event)+bytes.length;
    if(key_capture_failed||size>GV_KEY_TEXT_BYTES-key_capture.length){key_capture_failed=YES;return YES;}
    if(trace_input)printf("gv-direct: IME capture type=%u bytes=%lu source_time=%u key_time=%u\n",
        event.type,(unsigned long)bytes.length,event.time,key_capture_time);
    event.time=key_capture_time;event.height=0;
    [key_capture appendBytes:&event length:sizeof(event)];[key_capture appendData:bytes];
    *success=YES;return YES;
}
static BOOL capture_key_command(DirectInputView *client)
{
    if(client!=key_capture_client)return NO;
    key_capture_command=YES;return YES;
}
static void fail_key_capture(DirectInputView *client)
{ if(client==key_capture_client)key_capture_failed=YES; }
static bool resolve_native_key(struct gv_direct_request request,struct gv_direct_reply *reply)
{
    DirectKeyOffer *offer=key_offers[@(request.context)];
    if(!offer||!request.context||request.calls||request.data_bytes||key_capture)return false;
    if(offer.interpreted) {
        if(offer.client!=request.shared||offer.generation!=request.drawable)return false;
    } else {
        DirectInputView *client=text_clients[@(request.shared)];
        if(!client.enabled||client.generation!=request.drawable||client.guestWindow!=request.window)return true;
        key_capture=[NSMutableData new];if(!key_capture)return false;
        key_capture_client=client;key_capture_failed=key_capture_command=NO;
        key_capture_time=offer.time;
        offer.consumed=[client handleKey:offer.event];
        if(key_capture_command)offer.consumed=NO;
        offer.interpreted=YES;offer.client=request.shared;offer.generation=request.drawable;
        offer.failed=key_capture_failed||key_offers[@(request.context)]!=offer||key_capture.length>GV_KEY_BYTES-key_offer_bytes;
        offer.result=offer.failed ? nil:[key_capture copy];
        if(key_capture.length&&!offer.result)offer.failed=YES;
        if(offer.result){offer.cost+=offer.result.length;key_offer_bytes+=offer.result.length;}
        key_capture_client=nil;key_capture=nil;
        if(offer.failed)[client resetComposition];
    }
    if(offer.failed)return false;
    reply->value=(uint32_t)offer.result.length;reply->numbers[0]=offer.consumed;
    return true;
}
static bool release_native_key(struct gv_direct_request request)
{
    if(!request.context||request.calls||request.data_bytes)return false;
    DirectKeyOffer *offer=key_offers[@(request.context)];
    if(offer){key_offer_bytes-=offer.cost;[key_offers removeObjectForKey:@(request.context)];}
    return true;
}
