interface Probe {
  /** The model's short reply. */
  reply: string;
}

phase("单代理连通性测试");
const answer = await agent("连通性测试").ask<Probe>(
  "Reply with the single word OK and nothing else. Do not use any tool.",
);
return { reply: answer.reply, ok: answer.reply.trim().toUpperCase().includes("OK") };
