/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/. */

use std::sync::Arc;

use content_security_policy::CspList;
use malloc_size_of_derive::MallocSizeOf;
use serde::{Deserialize, Serialize};

use crate::{Metadata, ReferrerPolicy};

/// When a policy container is associated with a request, it has an additional state of "Client". As
/// per the spec:
///
/// `"client" is changed to a policy container during fetching. It provides a convenient way for
/// standards to not have to set request’s policy container.`
///
/// This can be achieved with an `Option` however this struct is used with the intent to reduce
/// ambiguity when mapping our implementation to the spec.
///
/// <https://fetch.spec.whatwg.org/#concept-request-policy-container>
#[derive(Clone, Debug, Default, Deserialize, MallocSizeOf, Serialize)]
pub enum RequestPolicyContainer {
    #[default]
    Client,
    PolicyContainer(#[conditional_malloc_size_of] Arc<PolicyContainer>),
}

impl RequestPolicyContainer {
    pub fn policy_container(&self) -> Option<&PolicyContainer> {
        match self {
            RequestPolicyContainer::Client => None,
            RequestPolicyContainer::PolicyContainer(policy_container) => Some(policy_container),
        }
    }
}

/// <https://html.spec.whatwg.org/multipage/#policy-containers>
#[derive(Clone, Debug, Default, Deserialize, MallocSizeOf, Serialize)]
pub struct PolicyContainer {
    /// <https://html.spec.whatwg.org/multipage/#policy-container-csp-list>
    pub csp_list: Option<CspList>,
    pub opener_policy: OpenerPolicy,
    /// <https://html.spec.whatwg.org/multipage/#policy-container-embedder-policy>
    pub embedder_policy: EmbedderPolicy,
    /// <https://html.spec.whatwg.org/multipage/#policy-container-referrer-policy>
    pub referrer_policy: ReferrerPolicy,
}

/// <https://html.spec.whatwg.org/multipage/#cross-origin-opener-policy>
#[derive(Clone, Copy, Debug, Default, Deserialize, MallocSizeOf, PartialEq, Serialize)]
pub enum OpenerPolicy {
    #[default]
    UnsafeNone,
    SameOriginAllowPopups,
    SameOrigin,
    NoopenerAllowPopups,
}

/// Both policy headers are single Structured Fields items, not lists.
fn policy_token(metadata: &Metadata, name: &'static str) -> Option<sfv::Token> {
    if !metadata.final_url.is_potentially_trustworthy() {
        return None;
    }
    let mut fields = metadata.headers.as_ref()?.get_all(name).iter();
    let field = fields.next()?;
    if fields.next().is_some() {
        return None;
    }
    let item: sfv::Item = sfv::Parser::new(field.as_bytes()).parse().ok()?;
    match item.bare_item {
        sfv::BareItem::Token(token) => Some(token),
        _ => None,
    }
}

impl OpenerPolicy {
    pub fn from_response(metadata: &Metadata) -> Self {
        match policy_token(metadata, "cross-origin-opener-policy").as_deref().map(|t| t.as_str()) {
            Some("same-origin") => Self::SameOrigin,
            Some("same-origin-allow-popups") => Self::SameOriginAllowPopups,
            Some("noopener-allow-popups") => Self::NoopenerAllowPopups,
            _ => Self::UnsafeNone,
        }
    }
}

impl EmbedderPolicy {
    pub fn from_response(metadata: &Metadata) -> Self {
        let value = match policy_token(metadata, "cross-origin-embedder-policy").as_deref().map(|t| t.as_str()) {
            Some("require-corp") => EmbedderPolicyValue::RequireCorp,
            Some("credentialless") => EmbedderPolicyValue::Credentialless,
            _ => EmbedderPolicyValue::UnsafeNone,
        };
        Self { value }
    }

    pub fn is_compatible_with_cross_origin_isolation(&self) -> bool {
        !matches!(self.value, EmbedderPolicyValue::UnsafeNone)
    }
}

impl PolicyContainer {
    /// <https://html.spec.whatwg.org/multipage/#cross-origin-isolated-capability>
    pub fn allows_cross_origin_isolation(&self, metadata: &Metadata) -> bool {
        let Some(headers) = &metadata.headers else { return true };
        let origin = metadata.final_url.origin();
        let origin = origin.ascii_serialization();
        headers.get_all("permissions-policy").iter().all(|header| {
            let Ok(dict) = sfv::Parser::new(header.as_bytes()).parse::<sfv::Dictionary>() else {
                return true;
            };
            match dict.get("cross-origin-isolated") {
                Some(sfv::ListEntry::InnerList(list)) => list.items.iter().any(|item| match &item.bare_item {
                    sfv::BareItem::Token(token) => matches!(token.as_str(), "self" | "*"),
                    sfv::BareItem::String(value) => value.as_str() == origin,
                    _ => false,
                }),
                _ => true,
            }
        })
    }

    pub fn set_csp_list(&mut self, csp_list: Option<CspList>) {
        self.csp_list = csp_list;
    }

    pub fn set_referrer_policy(&mut self, referrer_policy: ReferrerPolicy) {
        self.referrer_policy = referrer_policy;
    }

    pub fn get_referrer_policy(&self) -> ReferrerPolicy {
        // https://w3c.github.io/webappsec-referrer-policy/#referrer-policy-empty-string
        if self.referrer_policy == ReferrerPolicy::EmptyString {
            return ReferrerPolicy::default();
        }

        self.referrer_policy
    }
}

/// <https://html.spec.whatwg.org/multipage/#embedder-policy>
#[derive(Clone, Debug, Default, Deserialize, MallocSizeOf, Serialize)]
pub struct EmbedderPolicy {
    /// <https://html.spec.whatwg.org/multipage/#embedder-policy-value-2>
    pub value: EmbedderPolicyValue,
}

/// <https://html.spec.whatwg.org/multipage/#embedder-policy-value>
#[derive(Clone, Copy, Debug, Default, Deserialize, MallocSizeOf, Serialize)]
pub enum EmbedderPolicyValue {
    /// "unsafe-none"
    #[default]
    UnsafeNone,
    /// "require-corp"
    RequireCorp,
    Credentialless,
}
