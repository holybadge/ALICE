import { useCallback, useEffect, useRef, useState } from "react";
import type { UiMessage } from "./app-types";

export default function useMessageCenter() {
  const [messages, setMessages] = useState<UiMessage[]>([]);
  const nextMessageId = useRef(0);
  const messageTimers = useRef(new Map<number, number>());

  const dismissMessage = useCallback((id: number) => {
    const timer = messageTimers.current.get(id);
    if (timer !== undefined) window.clearTimeout(timer);
    messageTimers.current.delete(id);
    setMessages((current) => current.filter((message) => message.id !== id));
  }, []);

  const pushMessage = useCallback((kind: UiMessage["kind"], text: string, ...values: (string | number)[]) => {
    const id = ++nextMessageId.current;
    setMessages((current) => [{ id, kind, text, values }, ...current].slice(0, 5));
    const timer = window.setTimeout(() => dismissMessage(id), 5000);
    messageTimers.current.set(id, timer);
  }, [dismissMessage]);

  const setError = useCallback((value: string | null, ...values: (string | number)[]) => {
    if (value) pushMessage("error", value, ...values);
  }, [pushMessage]);

  const setNotice = useCallback((value: string, ...values: (string | number)[]) => {
    pushMessage("notice", value, ...values);
  }, [pushMessage]);

  useEffect(() => () => {
    for (const timer of messageTimers.current.values()) window.clearTimeout(timer);
    messageTimers.current.clear();
  }, []);

  return { messages, dismissMessage, pushMessage, setError, setNotice };
}
