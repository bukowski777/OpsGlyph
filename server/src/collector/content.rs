use serde::de::{MapAccess, Visitor};
use serde::{Deserialize, Deserializer, Serialize};
use std::fmt;

const BODY_LIMIT: usize = 8 * 1024;

#[derive(Clone, Eq, PartialEq, Deserialize, Serialize)]
#[serde(deny_unknown_fields)]
pub(crate) struct JsonCheck {
    field: String,
    equals: Expected,
}

#[derive(Clone, Eq, PartialEq, Deserialize, Serialize)]
#[serde(untagged)]
enum Expected {
    Text(String),
    Boolean(bool),
}

impl JsonCheck {
    pub(crate) fn valid(&self) -> bool {
        !self.field.trim().is_empty()
            && self.field.len() <= 64
            && !self.field.chars().any(char::is_control)
            && match &self.equals {
                Expected::Boolean(_) => true,
                Expected::Text(value) => {
                    !value.is_empty() && value.len() <= 128 && !value.chars().any(char::is_control)
                }
            }
    }

    // None means there is no trustworthy comparison, even if the status matched.
    pub(super) async fn matches(&self, mut response: reqwest::Response) -> Option<bool> {
        if response
            .content_length()
            .is_some_and(|len| len > BODY_LIMIT as u64)
        {
            return None;
        }
        let mut body = Vec::new();
        while let Some(chunk) = response.chunk().await.ok()? {
            if chunk.len() > BODY_LIMIT - body.len() {
                return None;
            }
            body.extend_from_slice(&chunk);
        }
        let mut parser = serde_json::Deserializer::from_slice(&body);
        let matched = parser.deserialize_map(self).ok()?;
        parser.end().ok()?;
        matched
    }
}

// Inspect the selected key before a map can silently merge duplicate fields.
impl<'de> Visitor<'de> for &JsonCheck {
    type Value = Option<bool>;

    fn expecting(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str("a JSON object")
    }

    fn visit_map<A: MapAccess<'de>>(self, mut map: A) -> Result<Self::Value, A::Error> {
        let mut matched = None;
        while let Some(key) = map.next_key::<String>()? {
            if key != self.field {
                map.next_value::<serde_json::Value>()?;
                continue;
            }
            if matched.is_some() {
                return Err(serde::de::Error::custom("ambiguous JSON field"));
            }
            matched = Some(match &self.equals {
                Expected::Text(value) => map.next_value::<String>()? == *value,
                Expected::Boolean(value) => map.next_value::<bool>()? == *value,
            });
        }
        Ok(matched)
    }
}
