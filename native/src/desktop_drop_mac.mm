#import <AppKit/AppKit.h>
#include "desktop_drop.hpp"

@interface DnyDropView : NSView <NSDraggingSource,NSDraggingDestination> {
@public
    desktop::Receiver receive;
}
@property(nonatomic) BOOL transientSource;
@property(nonatomic,strong) NSArray<NSURL *> *urls;
@end
@implementation DnyDropView
- (NSDragOperation)draggingEntered:(id<NSDraggingInfo>)sender {
    return receive ? NSDragOperationCopy : NSDragOperationNone;
}
- (BOOL)performDragOperation:(id<NSDraggingInfo>)sender {
    if (!receive) return NO;
    NSArray *urls=[sender.draggingPasteboard readObjectsForClasses:@[[NSURL class]]
        options:@{NSPasteboardURLReadingFileURLsOnlyKey:@YES}];
    desktop::Paths paths;
    for (NSURL *url in urls) if (url.isFileURL && url.fileSystemRepresentation)
        paths.emplace_back(url.fileSystemRepresentation);
    if (paths.empty()) return NO;
    receive(std::move(paths));
    return YES;
}
- (NSDragOperation)draggingSession:(NSDraggingSession *)session sourceOperationMaskForDraggingContext:(NSDraggingContext)context {
    return NSDragOperationCopy;
}
- (NSView *)hitTest:(NSPoint)p { return !self.transientSource && [super hitTest:p] ? self : nil; }
- (void)draggingSession:(NSDraggingSession *)session endedAtPoint:(NSPoint)point operation:(NSDragOperation)op {
    if (self.transientSource) [self removeFromSuperview];
}
- (void)mouseDown:(NSEvent *)event {}
- (void)mouseDragged:(NSEvent *)event {
    if (!self.urls.count) return;
    NSMutableArray *items=[NSMutableArray array];
    auto point=[self convertPoint:event.locationInWindow fromView:nil];
    for (NSURL *url in self.urls) {
        NSDraggingItem *item=[[NSDraggingItem alloc] initWithPasteboardWriter:url];
        [item setDraggingFrame:NSMakeRect(point.x-16,point.y-16,32,32)
                      contents:[[NSWorkspace sharedWorkspace] iconForFile:url.path]];
        [items addObject:item];
    }
    [self beginDraggingSessionWithItems:items event:event source:self];
}
@end

namespace desktop {
static NSPanel *panel;
static NSEvent *trigger;
void capture_drag() {
    trigger=NSApp.currentEvent;
}
bool start_drag(const Paths &files) {
    NSEvent *event=trigger;
    trigger=nil;
    if (!event || !event.window || files.empty() ||
        (event.type!=NSEventTypeLeftMouseDragged && event.type!=NSEventTypeRightMouseDragged) ||
        !([NSEvent pressedMouseButtons] & (1UL<<event.buttonNumber))) return false;
    NSView *view=event.window.contentView;
    if (!view) return false;
    DnyDropView *source=[[DnyDropView alloc] initWithFrame:view.bounds];
    source.transientSource=YES;
    NSMutableArray *urls=[NSMutableArray array];
    for (const auto &path:files) [urls addObject:[NSURL fileURLWithFileSystemRepresentation:path.c_str()
        isDirectory:std::filesystem::is_directory(path) relativeToURL:nil]];
    source.urls=urls;
    [view addSubview:source];
    [source mouseDragged:event];
    return true;
}
void pump() {}
void close() { [panel close]; panel=nil; }
bool show(const std::string &title,const std::string &message,const Paths &files,Receiver callback) {
    close();
    panel=[[NSPanel alloc] initWithContentRect:NSMakeRect(0,0,420,155)
        styleMask:NSWindowStyleMaskTitled|NSWindowStyleMaskClosable backing:NSBackingStoreBuffered defer:NO];
    panel.releasedWhenClosed=NO;
    panel.floatingPanel=YES;
    panel.hidesOnDeactivate=NO;
    panel.title=[NSString stringWithUTF8String:title.c_str()];
    DnyDropView *zone=[[DnyDropView alloc] initWithFrame:panel.contentView.bounds];
    zone->receive=std::move(callback);
    if (zone->receive) [zone registerForDraggedTypes:@[NSPasteboardTypeFileURL]];
    NSMutableArray *urls=[NSMutableArray array];
    for (const auto &path:files) [urls addObject:[NSURL fileURLWithFileSystemRepresentation:path.c_str()
        isDirectory:std::filesystem::is_directory(path) relativeToURL:nil]];
    zone.urls=urls;
    NSTextField *label=[NSTextField wrappingLabelWithString:[NSString stringWithUTF8String:message.c_str()]];
    label.alignment=NSTextAlignmentCenter;
    label.frame=NSMakeRect(12,30,396,75);
    [zone addSubview:label];
    panel.contentView=zone;
    [panel center];
    [panel makeKeyAndOrderFront:nil];
    return true;
}
}
