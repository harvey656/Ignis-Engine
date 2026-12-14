//! The fields of a behaviour-tree `action` node, parsed from the JSON the host passes to scripts (no dependencies).

/// The fields of an action node (`{"type": "action", "name": "shoot", "range": 8}`), read by key.
#[derive(Clone, Debug, Default)]
pub struct AiArgs { fields: Vec<(String, Json)> }
#[derive(Clone, Debug, PartialEq)]
enum Json { Null, Bool(bool), Num(f64), Str(String), Arr(Vec<Json>), Obj(Vec<(String, Json)>) }
impl AiArgs {
    fn get(&self, key: &str) -> Option<&Json> { self.fields.iter().find(|(k, _)| k == key).map(|(_, v)| v) }
    pub fn has(&self, key: &str) -> bool { self.get(key).is_some() }
    pub fn f32(&self, key: &str, default: f32) -> f32 { match self.get(key) { Some(Json::Num(n)) => *n as f32, Some(Json::Bool(b)) => *b as u8 as f32, _ => default } }
    pub fn bool(&self, key: &str, default: bool) -> bool { match self.get(key) { Some(Json::Bool(b)) => *b, Some(Json::Num(n)) => *n != 0.0, _ => default } }
    pub fn str(&self, key: &str) -> Option<&str> { match self.get(key) { Some(Json::Str(s)) => Some(s), _ => None } }
    pub fn vec3(&self, key: &str) -> Option<[f32; 3]> {
        match self.get(key) { Some(Json::Arr(a)) if a.len() == 3 => { let mut o = [0.0f32; 3]; for (i, v) in a.iter().enumerate() { match v { Json::Num(n) => o[i] = *n as f32, _ => return None } } Some(o) } _ => None }
    }
    pub fn parse(text: &str) -> AiArgs {
        let mut p = JsonParser { b: text.as_bytes(), i: 0, depth: 0 };
        match p.value() { Some(Json::Obj(fields)) => AiArgs { fields }, _ => AiArgs::default() }
    }
}
/// Nesting deeper than this is refused (the document is treated as invalid) instead of overflowing the stack.
const MAX_DEPTH: u32 = 64;
struct JsonParser<'a> { b: &'a [u8], i: usize, depth: u32 }
impl JsonParser<'_> {
    fn ws(&mut self) { while self.i < self.b.len() && (self.b[self.i] as char).is_whitespace() { self.i += 1; } }
    fn eat(&mut self, c: u8) -> bool {
        self.ws();
        if self.b.get(self.i) == Some(&c) { self.i += 1; true } else { false }
    }
    fn value(&mut self) -> Option<Json> {
        self.ws();
        match *self.b.get(self.i)? {
            b'{' | b'[' => {
                if self.depth >= MAX_DEPTH { return None; }
                self.depth += 1;
                let v = if self.b[self.i] == b'{' { self.object() } else { self.array() };
                self.depth -= 1;
                v
            }
            b'"' => self.string().map(Json::Str),
            b't' if self.b[self.i..].starts_with(b"true") => { self.i += 4; Some(Json::Bool(true)) }
            b'f' if self.b[self.i..].starts_with(b"false") => { self.i += 5; Some(Json::Bool(false)) }
            b'n' if self.b[self.i..].starts_with(b"null") => { self.i += 4; Some(Json::Null) }
            _ => {
                let st = self.i;
                while self.i < self.b.len() && matches!(self.b[self.i], b'-' | b'+' | b'.' | b'e' | b'E' | b'0'..=b'9') { self.i += 1; }
                std::str::from_utf8(&self.b[st..self.i]).ok()?.parse::<f64>().ok().map(Json::Num)
            }
        }
    }
    fn object(&mut self) -> Option<Json> {
        self.i += 1;
        let mut f = Vec::new();
        if self.eat(b'}') { return Some(Json::Obj(f)); }
        loop {
            self.ws();
            if self.b.get(self.i) != Some(&b'"') { return None; }
            let k = self.string()?;
            if !self.eat(b':') { return None; }
            f.push((k, self.value()?));
            if self.eat(b',') { continue; }
            if self.eat(b'}') { return Some(Json::Obj(f)); }
            return None;
        }
    }
    fn array(&mut self) -> Option<Json> {
        self.i += 1;
        let mut a = Vec::new();
        if self.eat(b']') { return Some(Json::Arr(a)); }
        loop {
            a.push(self.value()?);
            if self.eat(b',') { continue; }
            if self.eat(b']') { return Some(Json::Arr(a)); }
            return None;
        }
    }
    fn hex4(&mut self) -> Option<u32> {
        let h = self.b.get(self.i..self.i + 4)?;
        self.i += 4;
        u32::from_str_radix(std::str::from_utf8(h).ok()?, 16).ok()
    }
    /// A string at `self.i` (on its opening quote), with all JSON escapes: `\" \\ \/ \b \f \n \r \t \uXXXX` (surrogate pairs joined; a lone surrogate becomes U+FFFD).
    fn string(&mut self) -> Option<String> {
        self.i += 1;
        let mut s = Vec::new();
        while let Some(&c) = self.b.get(self.i) {
            self.i += 1;
            match c {
                b'"' => return Some(String::from_utf8_lossy(&s).into_owned()),
                b'\\' => {
                    let e = *self.b.get(self.i)?;
                    self.i += 1;
                    let ch = match e {
                        b'"' => '"', b'\\' => '\\', b'/' => '/', b'b' => '\u{8}', b'f' => '\u{c}', b'n' => '\n', b'r' => '\r', b't' => '\t',
                        b'u' => {
                            let hi = self.hex4()?;
                            let code = if (0xD800..0xDC00).contains(&hi) && self.b[self.i..].starts_with(b"\\u") {
                                let save = self.i;
                                self.i += 2;
                                match self.hex4() {
                                    Some(lo) if (0xDC00..0xE000).contains(&lo) => 0x10000 + ((hi - 0xD800) << 10) + (lo - 0xDC00),
                                    _ => { self.i = save; hi }
                                }
                            } else { hi };
                            char::from_u32(code).unwrap_or('\u{FFFD}')
                        }
                        _ => return None,
                    };
                    let mut buf = [0u8; 4];
                    s.extend_from_slice(ch.encode_utf8(&mut buf).as_bytes());
                }
                _ => s.push(c),
            }
        }
        None
    }
}

#[cfg(test)]
mod ai_args_tests {
    use super::*;
    #[test]
    fn parses_action_node_fields() {
        let a = AiArgs::parse(r#"{"type":"action","name":"shoot","range":8.5,"loud":true,"to":[1,-2.5,3e1],"text":"a \"q\" b","nested":{"x":[1,2,{"y":null}]}}"#);
        assert_eq!(a.str("name"), Some("shoot"));
        assert_eq!(a.f32("range", 0.0), 8.5);
        assert!(a.bool("loud", false));
        assert_eq!(a.vec3("to"), Some([1.0, -2.5, 30.0]));
        assert_eq!(a.str("text"), Some("a \"q\" b"));
        assert!(a.has("nested") && !a.has("missing"));
        assert_eq!(a.f32("missing", 3.0), 3.0);
        assert_eq!(a.vec3("range"), None);
    }
    #[test]
    fn bad_json_gives_empty_args() {
        for t in ["", "{", "[1,2]", "{\"a\":}", "{\"a\" 1}", "nope", "{\"a\":\"\\x\"}", "{\"a\":\"\\u12\"}", "{1:2}"] { let a = AiArgs::parse(t); assert!(!a.has("a"), "{t}"); }
    }
    #[test]
    fn escapes() {
        let a = AiArgs::parse(r#"{"a":"tab\there\nnl \/ \u00e9 \u20AC \ud83d\ude00 \ud800x \b\f"}"#);
        assert_eq!(a.str("a"), Some("tab\there\nnl / \u{e9} \u{20ac} \u{1f600} \u{fffd}x \u{8}\u{c}"));
    }
    #[test]
    fn deep_nesting_is_refused_not_a_crash() {
        let deep = format!("{{\"a\":{}1{}}}", "[".repeat(100_000), "]".repeat(100_000));
        assert!(!AiArgs::parse(&deep).has("a"));
        let ok = format!("{{\"a\":{}1{}}}", "[".repeat(60), "]".repeat(60));
        assert!(AiArgs::parse(&ok).has("a"));
    }
}
