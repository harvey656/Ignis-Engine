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
        let mut p = JsonParser { b: text.as_bytes(), i: 0 };
        match p.value() { Some(Json::Obj(fields)) => AiArgs { fields }, _ => AiArgs::default() }
    }
}
struct JsonParser<'a> { b: &'a [u8], i: usize }
impl<'a> JsonParser<'a> {
    fn ws(&mut self) { while self.i < self.b.len() && (self.b[self.i] as char).is_whitespace() { self.i += 1; } }
    fn eat(&mut self, c: u8) -> bool { self.ws(); if self.b.get(self.i) == Some(&c) { self.i += 1; true } else { false } }
    fn value(&mut self) -> Option<Json> {
        self.ws();
        match *self.b.get(self.i)? {
            b'{' => { self.i += 1; let mut f = Vec::new(); if self.eat(b'}') { return Some(Json::Obj(f)); } loop { let Json::Str(k) = self.value()? else { return None }; if !self.eat(b':') { return None; } f.push((k, self.value()?)); if self.eat(b',') { continue; } if self.eat(b'}') { return Some(Json::Obj(f)); } return None; } }
            b'[' => { self.i += 1; let mut a = Vec::new(); if self.eat(b']') { return Some(Json::Arr(a)); } loop { a.push(self.value()?); if self.eat(b',') { continue; } if self.eat(b']') { return Some(Json::Arr(a)); } return None; } }
            b'"' => { self.i += 1; let mut s = Vec::new(); while let Some(&c) = self.b.get(self.i) { self.i += 1; match c { b'"' => return Some(Json::Str(String::from_utf8_lossy(&s).into_owned())), b'\\' => { let e = *self.b.get(self.i)?; self.i += 1; s.push(match e { b'n' => b'\n', b't' => b'\t', b'r' => b'\r', other => other }); } _ => s.push(c) } } None }
            b't' if self.b[self.i..].starts_with(b"true") => { self.i += 4; Some(Json::Bool(true)) }
            b'f' if self.b[self.i..].starts_with(b"false") => { self.i += 5; Some(Json::Bool(false)) }
            b'n' if self.b[self.i..].starts_with(b"null") => { self.i += 4; Some(Json::Null) }
            _ => { let st = self.i; while self.i < self.b.len() && matches!(self.b[self.i], b'-' | b'+' | b'.' | b'e' | b'E' | b'0'..=b'9') { self.i += 1; } std::str::from_utf8(&self.b[st..self.i]).ok()?.parse::<f64>().ok().map(Json::Num) }
        }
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
        for t in ["", "{", "[1,2]", "{\"a\":}", "{\"a\" 1}", "nope"] { let a = AiArgs::parse(t); assert!(!a.has("a"), "{t}"); }
    }
}
