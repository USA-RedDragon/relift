//! The iOS guest. An iOS (platform 2) or Mac Catalyst (platform 6) app
//! runs on the macOS shared cache, `/System/iOSSupport` and its own
//! embedded frameworks: [`paths`] maps the library paths an app links
//! to cache images and [`closure`] finds every image the app can run.

pub mod closure;
pub mod paths;
