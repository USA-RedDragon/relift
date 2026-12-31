use super::{Flow, Graph, Isa, Options, Res, readcheck, stop};
use std::borrow::Cow;

pub(in super::super) fn project<'a>(
    words: &'a [u32],
    mut graph: Graph,
    options: &Options,
) -> Res<(Graph, Cow<'a, [u32]>)> {
    let [prefix @ .., clear, export, end] = graph.nodes.as_slice() else {
        return Ok((graph, Cow::Borrowed(words)));
    };
    if export.inst.name() != "EXP"
        || export.inst.raw[0] & 15 != 0
        || export.inst.field("TGT") != Some(0)
    {
        return Ok((graph, Cow::Borrowed(words)));
    }
    if clear.inst.raw[0] != readcheck::export::clear(options.wave64) {
        return Err(stop("checked disabled color without wave EXEC clear"));
    }
    if !matches!(export.inst.raw[0], 0xf800_1800 | 0xf800_1c00)
        || clear.flow != Flow::Next(prefix.len() + 1)
        || export.flow != Flow::Next(prefix.len() + 2)
        || end.flow != Flow::End
        || end.inst.name() != "S_ENDPGM"
        || end.word + 1 != words.len()
    {
        return Err(stop("checked disabled color needs sole VM DONE at end"));
    }
    if prefix
        .iter()
        .any(|node| node.flow.successors().any(|to| to > prefix.len()))
    {
        return Err(stop("checked disabled export bypasses EXEC clear"));
    }
    let mut code = words[..clear.word].to_vec();
    code.extend([0xf800_1890, 0, end.inst.raw[0]]);
    graph = Graph::decode(Isa::Ps5, &code).map_err(|_| stop("checked retirement control"))?;
    readcheck::export::prove(&graph, options.color_format)?;
    Ok((graph, Cow::Owned(code)))
}
