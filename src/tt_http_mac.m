/* Native HTTP(S) for the macOS build. The system curl on 10.9 (7.30, SecureTransport) ignores -k and its root store
 * is too old for the account site, so Now Playing, downloads and the account lookup go through NSURLConnection:
 * it accepts the TiVo's self-signed certificate, answers Digest challenges and keeps the session cookie. */
#import <Foundation/Foundation.h>
#include <stdlib.h>
#include <string.h>
#include "tt.h"

@interface TTHTTP : NSObject <NSURLConnectionDelegate, NSURLConnectionDataDelegate>
{
@public
    NSString *user, *pass;
    NSFileHandle *fh;
    NSMutableData *buf;
    BOOL done, failed, failHTTP;
    NSInteger status;
}
@end

@implementation TTHTTP
- (void)connection:(NSURLConnection *)c willSendRequestForAuthenticationChallenge:(NSURLAuthenticationChallenge *)ch
{
    NSURLProtectionSpace *ps = [ch protectionSpace];
    NSString *m = [ps authenticationMethod];
    if ([m isEqualToString:NSURLAuthenticationMethodServerTrust]) {
        SecTrustRef t = [ps serverTrust];
        if (t) [[ch sender] useCredential:[NSURLCredential credentialForTrust:t] forAuthenticationChallenge:ch];
        else [[ch sender] continueWithoutCredentialForAuthenticationChallenge:ch];
    } else if (user && [ch previousFailureCount] == 0 &&
               ([m isEqualToString:NSURLAuthenticationMethodHTTPDigest] || [m isEqualToString:NSURLAuthenticationMethodHTTPBasic])) {
        [[ch sender] useCredential:[NSURLCredential credentialWithUser:user password:pass persistence:NSURLCredentialPersistenceNone]
            forAuthenticationChallenge:ch];
    } else {
        [[ch sender] cancelAuthenticationChallenge:ch];
    }
}
- (BOOL)connectionShouldUseCredentialStorage:(NSURLConnection *)c { return NO; }
- (void)connection:(NSURLConnection *)c didReceiveResponse:(NSURLResponse *)r
{
    if ([r isKindOfClass:[NSHTTPURLResponse class]]) {
        status = [(NSHTTPURLResponse *)r statusCode];
        if (failHTTP && status >= 400) { failed = YES; done = YES; [c cancel]; }
    }
}
- (void)connection:(NSURLConnection *)c didReceiveData:(NSData *)d
{
    if (fh) { @try { [fh writeData:d]; } @catch (NSException *e) { failed = YES; done = YES; [c cancel]; } }
    else [buf appendData:d];
}
- (void)connectionDidFinishLoading:(NSURLConnection *)c { done = YES; }
- (void)connection:(NSURLConnection *)c didFailWithError:(NSError *)e { failed = YES; done = YES; }
@end

/* One request. user/pass: Digest or Basic login. post_key/post_val: a urlencoded form field (makes it a POST).
 * outfile: stream the body there instead of into *body. Returns 0 on success (HTTP < 400 if fail_http). */
int tt_http_native(const char *url, const char *user, const char *pass, const char *post_key, const char *post_val,
                   const char *outfile, int fail_http, int total_secs, char **body, size_t *len)
{
    int rc = -1;
    if (body) *body = NULL;
    if (len) *len = 0;
    @autoreleasepool {
        NSURL *u = [NSURL URLWithString:[NSString stringWithUTF8String:url]];
        if (!u) return -1;
        NSMutableURLRequest *rq = [NSMutableURLRequest requestWithURL:u cachePolicy:NSURLRequestReloadIgnoringLocalCacheData
                                                      timeoutInterval:total_secs > 0 ? total_secs : 60];
        if (post_key) {
            NSCharacterSet *ok = [NSCharacterSet characterSetWithCharactersInString:@"abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-._~"];
            NSString *v = [[NSString stringWithUTF8String:post_val ? post_val : ""] stringByAddingPercentEncodingWithAllowedCharacters:ok];
            [rq setHTTPMethod:@"POST"];
            [rq setValue:@"application/x-www-form-urlencoded" forHTTPHeaderField:@"Content-Type"];
            [rq setHTTPBody:[[NSString stringWithFormat:@"%s=%@", post_key, v] dataUsingEncoding:NSUTF8StringEncoding]];
        }
        TTHTTP *h = [TTHTTP new];
        if (user) { h->user = [NSString stringWithUTF8String:user]; h->pass = [NSString stringWithUTF8String:pass ? pass : ""]; }
        h->failHTTP = fail_http != 0;
        if (outfile) {
            [[NSFileManager defaultManager] createFileAtPath:[NSString stringWithUTF8String:outfile] contents:nil attributes:nil];
            h->fh = [NSFileHandle fileHandleForWritingAtPath:[NSString stringWithUTF8String:outfile]];
            if (!h->fh) return -1;
        } else h->buf = [NSMutableData data];
        NSURLConnection *c = [[NSURLConnection alloc] initWithRequest:rq delegate:h startImmediately:NO];
        [c scheduleInRunLoop:[NSRunLoop currentRunLoop] forMode:NSDefaultRunLoopMode];
        [c start];
        NSDate *deadline = total_secs > 0 ? [NSDate dateWithTimeIntervalSinceNow:total_secs] : nil;
        while (!h->done) {
            [[NSRunLoop currentRunLoop] runMode:NSDefaultRunLoopMode beforeDate:[NSDate dateWithTimeIntervalSinceNow:0.25]];
            if (deadline && [deadline timeIntervalSinceNow] < 0) { h->failed = YES; [c cancel]; break; }
        }
        [h->fh closeFile];
        if (!h->failed) {
            rc = 0;
            if (!outfile && body) {
                size_t n = [h->buf length];
                char *b = malloc(n + 1);
                if (!b) return -1;
                memcpy(b, [h->buf bytes], n); b[n] = 0;
                *body = b;
                if (len) *len = n;
            }
        }
    }
    return rc;
}
