// Format-only synthetic descriptions. No WebRTC stack or network is started.
export function sdp(offer, ip = "8.8.8.8", port = "49123") {
  const fingerprint = (offer ? "A2:" : "4E:").repeat(31) + "BC";
  return [
    "v=0", "o=rtc 123456 0 IN IP4 " + ip, "s=-", "t=0 0", "a=group:BUNDLE 0",
    "a=msid-semantic:WMS *", "a=ice-options:ice2", "a=fingerprint:sha-256 " + fingerprint,
    "m=application " + port + " UDP/DTLS/SCTP webrtc-datachannel", "c=IN IP4 " + ip, "a=mid:0",
    "a=sendrecv", "a=sctp-port:5000", "a=max-message-size:32768",
    "a=setup:" + (offer ? "actpass" : "active"), "a=ice-ufrag:Ab+/",
    "a=ice-pwd:12345678901234567890/+",
    "a=candidate:1 1 UDP 1694498815 " + ip + " " + port + " typ srflx raddr 0.0.0.0 rport 0",
    "a=end-of-candidates", "",
  ].join("\r\n");
}

export function options(method, body = null, bearer = "", src = "198.51.100.10", extra = {}) {
  const headers = {};
  if (src) headers["cf-connecting-ip"] = src;
  if (body !== null) {
    headers["content-type"] = "text/plain";
    headers["content-length"] = String(Buffer.byteLength(body));
  }
  if (bearer) headers.authorization = "Bearer " + bearer;
  return { method, body, headers: { ...headers, ...extra } };
}
