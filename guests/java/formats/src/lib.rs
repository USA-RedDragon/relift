//! Java ME guest formats, read from bytes: the JAR container ([`jar`]), JAR
//! manifests and MIDP application descriptors ([`manifest`]), MIDlet suite
//! attributes ([`midlet`]), class files ([`class`]) and the inventory of a
//! MIDlet suite ([`suite`]).
//!
//! Signatures are never verified and never required.

pub mod class;
pub mod jar;
pub mod manifest;
pub mod midlet;
pub mod suite;
