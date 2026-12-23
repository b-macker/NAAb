# Chapter 19: Hashing and Random Values

```naab
main {
    let digest = crypto.sha256("hello")
    print(digest.length())                          // Output: 64
    print(crypto.compare_digest(digest, crypto.sha256("hello")))    // Output: true

    let encoded = crypto.base64_encode("hello")
    print(encoded, crypto.base64_decode(encoded))   // Output: aGVsbG8= hello

    print(crypto.random_bytes(16).length())         // Output: 16
    print(crypto.random_int(1, 6) <= 6)             // Output: true
}
```

*   `sha256` and `sha512` are the ones to use. `md5` and `sha1` exist for checking old checksums, and governance reports them.
*   `compare_digest` takes the same time whether or not the values match. Use it to compare secrets.
*   `random_bytes`, `random_string`, `random_int` and `generate_token` use the system's secure random source.

The module has no encryption, no HMAC and no password hashing. Use a library in another language for those:

```naab
main {
    let key = "shared key"
    let message = "pay 10"
    let signature = <<python[key, message]
import hashlib, hmac
hmac.new(key.encode(), message.encode(), hashlib.sha256).hexdigest()
    >>
    print(signature.length())                       // Output: 64
}
```

Keep keys out of the source. Read them with `env.get()`, and let `govern.json` say who may read which variable.

**Next Chapter:** [Chapter 20](chapter20.md) covers AI agents.
