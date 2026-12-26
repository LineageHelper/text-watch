"""Читает сообщения вебхука из одного канала и пересылает в другой без дублей."""
import os
import time

import discord

TOKEN = os.environ["DISCORD_TOKEN"]
SOURCE_ID = int(os.environ["SOURCE_CHANNEL_ID"])  # сюда пишет вебхук программы
TARGET_ID = int(os.environ["TARGET_CHANNEL_ID"])  # сюда бот пересылает
WINDOW = 60  # секунд: одинаковые сообщения в этом окне считаются дублями

intents = discord.Intents.default()
intents.message_content = True
client = discord.Client(intents=intents)
recent = {}  # строка -> когда переслали


@client.event
async def on_message(message):
    if message.channel.id != SOURCE_ID or message.webhook_id is None:
        return
    now = time.monotonic()
    for key, when in list(recent.items()):
        if now - when >= WINDOW:
            del recent[key]
    lines = dict.fromkeys(x.strip() for x in message.content.splitlines() if x.strip())
    new = [x for x in lines if x not in recent]
    if not new:
        return
    for x in new:  # отмечаем до отправки, чтобы второй игрок не проскочил
        recent[x] = now
    try:
        target = client.get_channel(TARGET_ID) or await client.fetch_channel(TARGET_ID)
        files = [await a.to_file() for a in message.attachments]
        await target.send("\n".join(new), files=files, allowed_mentions=discord.AllowedMentions.none())
    except discord.DiscordException as error:
        for x in new:
            recent.pop(x, None)
        print("Не удалось переслать:", error)


client.run(TOKEN)
