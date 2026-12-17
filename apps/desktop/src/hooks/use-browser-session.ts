import { startTransition, useCallback, useEffect, useRef, useState } from "react";
import { callBackend } from "../backend";
import type { GalleryMode } from "../virtual-gallery";
import type { PrimaryView } from "../sidebar";
import type { DesktopPreferences } from "../preferences";
import type {
  AppliedFilters,
  BrowserSession,
  Collection,
  FilterDraft,
  GalleryRoute,
  ImageQueryResponse,
  ImageSummary,
} from "../app-types";
import {
  cloneAppliedFilters,
  cloneFilterDraft,
  defaultDraft,
  defaultFilters,
  imageQuery,
} from "../filter-model";

interface UseBrowserSessionArgs {
  desktopPreferences: DesktopPreferences;
  setError: (message: string | null) => void;
}

interface SessionFilterBridge {
  filterDraft: FilterDraft;
  appliedFilterDraftRef: React.MutableRefObject<FilterDraft>;
  appliedFiltersRef: React.MutableRefObject<AppliedFilters>;
  setFilterDraft: React.Dispatch<React.SetStateAction<FilterDraft>>;
}

export function useBrowserSession({ desktopPreferences, setError }: UseBrowserSessionArgs) {
  const [view, setView] = useState<PrimaryView>("overview");
  const [galleryTransition, setGalleryTransition] = useState<"open" | "back">("open");
  const [galleryMode, setGalleryMode] = useState<GalleryMode>(() => desktopPreferences.defaultGalleryMode);
  const [galleryScale, setGalleryScale] = useState(1);
  const [gridColumns, setGridColumns] = useState<6 | 10 | 16>(10);
  const [scrollToTopToken, setScrollToTopToken] = useState(0);
  const scrollToTopSequenceRef = useRef(0);
  const [galleryAtTop, setGalleryAtTop] = useState(true);

  const [selectedCollection, setSelectedCollection] = useState<string | null>(null);
  const selectedCollectionRef = useRef<string | null>(null);
  const currentBrowserScopeRef = useRef("overview");
  const lastGalleryRouteRef = useRef<GalleryRoute>({ kind: "collections" });
  const browserSessionsRef = useRef(new Map<string, BrowserSession>());
  const galleryScrollTopRef = useRef(0);

  const [images, setImages] = useState<ImageSummary[]>([]);
  const imagesRef = useRef<ImageSummary[]>([]);
  const [totalCount, setTotalCount] = useState<number | null>(null);
  const [nextCursor, setNextCursor] = useState<string | null>(null);
  const nextCursorRef = useRef<string | null>(null);
  const loadMorePromiseRef = useRef<Promise<ImageSummary[]> | null>(null);
  const [loadingImages, setLoadingImages] = useState(false);
  const loadingImagesRef = useRef(false);
  const firstImagePageLoadedRef = useRef(false);
  const queryGeneration = useRef(0);
  const [galleryKey, setGalleryKey] = useState(0);
  const [selectedImage, setSelectedImage] = useState<ImageSummary | null>(null);
  const [selectedImageIds, setSelectedImageIds] = useState<Set<string>>(new Set());
  const [selectedImageDetails, setSelectedImageDetails] = useState<Record<string, ImageSummary>>({});
  const [selectedCollectionCardIds] = useState<Set<string>>(new Set());

  const clearLocateRequestRef = useRef<() => void>(() => undefined);
  const appliedFiltersBridgeRef = useRef<AppliedFilters>(defaultFilters);
  const filterBridgeRef = useRef<SessionFilterBridge | null>(null);
  const collectionsBridgeRef = useRef<Collection[]>([]);

  const clearPendingGalleryScrollCommands = useCallback(() => {
    setScrollToTopToken(0);
    clearLocateRequestRef.current();
  }, []);

  const handleScrollToTop = useCallback(() => {
    clearLocateRequestRef.current();
    setScrollToTopToken(++scrollToTopSequenceRef.current);
  }, []);

  const handleScrollToTopHandled = useCallback((token: number) => {
    setScrollToTopToken((current) => (current === token ? 0 : current));
  }, []);

  const resetImages = useCallback(
    async (collectionId: string | null, filters: AppliedFilters = appliedFiltersBridgeRef.current) => {
      if (collectionId !== selectedCollectionRef.current) return;
      clearPendingGalleryScrollCommands();
      const generation = ++queryGeneration.current;
      loadMorePromiseRef.current = null;
      firstImagePageLoadedRef.current = false;
      loadingImagesRef.current = true;
      setLoadingImages(true);
      setGalleryKey(generation);
      galleryScrollTopRef.current = 0;
      setGalleryAtTop(true);
      setImages([]);
      setTotalCount(null);
      nextCursorRef.current = null;
      setNextCursor(null);
      setSelectedImage(null);
      setSelectedImageIds(new Set());
      setSelectedImageDetails({});
      try {
        const response = await callBackend<ImageQueryResponse>(
          "images.query",
          imageQuery(collectionId, filters),
        );
        if (generation !== queryGeneration.current) return;
        firstImagePageLoadedRef.current = true;
        setImages(response.items);
        setTotalCount(
          typeof response.totalCount === "number"
            ? response.totalCount
            : response.nextCursor === null
              ? response.items.length
              : null,
        );
        nextCursorRef.current = response.nextCursor;
        setNextCursor(response.nextCursor);
      } catch (reason) {
        if (generation === queryGeneration.current) {
          setError(reason instanceof Error ? reason.message : String(reason));
        }
      } finally {
        if (generation === queryGeneration.current) {
          loadingImagesRef.current = false;
          setLoadingImages(false);
        }
      }
    },
    [clearPendingGalleryScrollCommands, setError],
  );

  const loadMoreImages = useCallback((): Promise<ImageSummary[]> => {
    if (loadMorePromiseRef.current) return loadMorePromiseRef.current;
    const cursor = nextCursorRef.current;
    if (!cursor) return Promise.resolve([]);
    const generation = queryGeneration.current;
    loadingImagesRef.current = true;
    setLoadingImages(true);
    const request = (async () => {
      try {
        const response = await callBackend<ImageQueryResponse>(
          "images.query",
          imageQuery(selectedCollectionRef.current, appliedFiltersBridgeRef.current, cursor),
        );
        if (generation !== queryGeneration.current) return [];
        setImages((current) => {
          const known = new Set(current.map((image) => image.imageId));
          return [...current, ...response.items.filter((image) => !known.has(image.imageId))];
        });
        nextCursorRef.current = response.nextCursor;
        setNextCursor(response.nextCursor);
        return response.items;
      } catch (reason) {
        if (generation === queryGeneration.current) {
          setError(reason instanceof Error ? reason.message : String(reason));
        }
        return [];
      } finally {
        if (generation === queryGeneration.current) {
          loadingImagesRef.current = false;
          setLoadingImages(false);
        }
      }
    })();
    loadMorePromiseRef.current = request;
    void request.finally(() => {
      if (loadMorePromiseRef.current === request) loadMorePromiseRef.current = null;
    });
    return request;
  }, [setError]);

  useEffect(() => {
    imagesRef.current = images;
  }, [images]);

  useEffect(() => {
    if (view !== "overview" && view !== "browser") {
      clearPendingGalleryScrollCommands();
    }
  }, [clearPendingGalleryScrollCommands, view]);

  const saveCurrentBrowserSession = useCallback(() => {
    const filterBridge = filterBridgeRef.current;
    if (!filterBridge) return;
    browserSessionsRef.current.set(currentBrowserScopeRef.current, {
      draft: cloneFilterDraft(filterBridge.filterDraft),
      appliedDraft: cloneFilterDraft(filterBridge.appliedFilterDraftRef.current),
      applied: cloneAppliedFilters(filterBridge.appliedFiltersRef.current),
      images,
      totalCount,
      nextCursor: nextCursorRef.current,
      firstPageLoaded: firstImagePageLoadedRef.current,
      selectedImage,
      selectedImageIds: new Set(selectedImageIds),
      selectedImageDetails: { ...selectedImageDetails },
      galleryMode,
      galleryScale,
      gridColumns,
      scrollTop: galleryScrollTopRef.current,
    });
  }, [
    galleryMode,
    galleryScale,
    gridColumns,
    images,
    selectedImage,
    selectedImageDetails,
    selectedImageIds,
    totalCount,
  ]);

  const chooseCollection = useCallback(
    async (id: string | null) => {
      const scope = id === null ? "overview" : `collection:${id}`;
      if (scope === currentBrowserScopeRef.current) {
        selectedCollectionRef.current = id;
        setSelectedCollection(id);
        if (!firstImagePageLoadedRef.current && !loadingImagesRef.current) await resetImages(id);
        return;
      }
      clearPendingGalleryScrollCommands();
      saveCurrentBrowserSession();
      const generation = ++queryGeneration.current;
      loadMorePromiseRef.current = null;
      loadingImagesRef.current = false;
      setLoadingImages(false);
      currentBrowserScopeRef.current = scope;
      selectedCollectionRef.current = id;
      setSelectedCollection(id);
      setError(null);
      const filterBridge = filterBridgeRef.current;
      const saved = browserSessionsRef.current.get(scope);
      if (saved) {
        const draft = cloneFilterDraft(saved.draft);
        const applied = cloneAppliedFilters(saved.applied);
        if (filterBridge) {
          filterBridge.appliedFiltersRef.current = applied;
          filterBridge.appliedFilterDraftRef.current = cloneFilterDraft(saved.appliedDraft);
          filterBridge.setFilterDraft(draft);
        }
        appliedFiltersBridgeRef.current = applied;
        setImages(saved.images);
        setTotalCount(saved.totalCount);
        firstImagePageLoadedRef.current = saved.firstPageLoaded;
        nextCursorRef.current = saved.nextCursor;
        setNextCursor(saved.nextCursor);
        setSelectedImage(saved.selectedImage);
        setSelectedImageIds(new Set(saved.selectedImageIds));
        setSelectedImageDetails({ ...saved.selectedImageDetails });
        setGalleryMode(saved.galleryMode);
        setGalleryScale(saved.galleryScale);
        setGridColumns(saved.gridColumns);
        galleryScrollTopRef.current = saved.scrollTop;
        setGalleryAtTop(saved.scrollTop <= 2);
        setGalleryKey(generation);
        if (!saved.firstPageLoaded) await resetImages(id, applied);
        return;
      }
      const draft = cloneFilterDraft(defaultDraft);
      const applied = cloneAppliedFilters(defaultFilters);
      if (filterBridge) {
        filterBridge.setFilterDraft(draft);
        filterBridge.appliedFilterDraftRef.current = cloneFilterDraft(draft);
        filterBridge.appliedFiltersRef.current = applied;
      }
      appliedFiltersBridgeRef.current = applied;
      galleryScrollTopRef.current = 0;
      setGalleryAtTop(true);
      setGalleryMode(desktopPreferences.defaultGalleryMode);
      setGalleryScale(1);
      setGridColumns(10);
      await resetImages(id, applied);
    },
    [
      clearPendingGalleryScrollCommands,
      desktopPreferences.defaultGalleryMode,
      resetImages,
      saveCurrentBrowserSession,
      setError,
    ],
  );

  const navigate = useCallback(
    (target: Exclude<PrimaryView, "browser">) => {
      clearPendingGalleryScrollCommands();
      if (view === "overview" || view === "browser") saveCurrentBrowserSession();
      if (target === "collections") {
        const route = lastGalleryRouteRef.current;
        if (
          route.kind === "browser" &&
          collectionsBridgeRef.current.some((item) => item.id === route.collectionId)
        ) {
          setGalleryTransition("open");
          startTransition(() => setView("browser"));
          void chooseCollection(route.collectionId);
        } else {
          lastGalleryRouteRef.current = { kind: "collections" };
          setGalleryTransition("back");
          startTransition(() => setView("collections"));
        }
        return;
      }
      startTransition(() => setView(target));
      if (target === "overview") void chooseCollection(null);
    },
    [chooseCollection, clearPendingGalleryScrollCommands, saveCurrentBrowserSession, view],
  );

  const openCollection = useCallback(
    (id: string) => {
      clearPendingGalleryScrollCommands();
      lastGalleryRouteRef.current = { kind: "browser", collectionId: id };
      setGalleryTransition("open");
      startTransition(() => setView("browser"));
      void chooseCollection(id);
    },
    [chooseCollection, clearPendingGalleryScrollCommands],
  );

  const showCollections = useCallback(() => {
    clearPendingGalleryScrollCommands();
    saveCurrentBrowserSession();
    lastGalleryRouteRef.current = { kind: "collections" };
    setGalleryTransition("back");
    startTransition(() => setView("collections"));
  }, [clearPendingGalleryScrollCommands, saveCurrentBrowserSession]);

  const handleGalleryScrollPosition = useCallback((scrollTop: number) => {
    galleryScrollTopRef.current = scrollTop;
    setGalleryAtTop(scrollTop <= 2);
    const session = browserSessionsRef.current.get(currentBrowserScopeRef.current);
    if (session) session.scrollTop = scrollTop;
  }, []);

  const resetAfterCatalogRestore = useCallback(async () => {
    browserSessionsRef.current.clear();
    currentBrowserScopeRef.current = "overview";
    selectedCollectionRef.current = null;
    lastGalleryRouteRef.current = { kind: "collections" };
    setSelectedCollection(null);
    setView("overview");
    await resetImages(null, defaultFilters);
  }, [resetImages]);

  return {
    view,
    setView,
    galleryTransition,
    galleryMode,
    setGalleryMode,
    galleryScale,
    setGalleryScale,
    gridColumns,
    setGridColumns,
    scrollToTopToken,
    setScrollToTopToken,
    galleryAtTop,
    selectedCollection,
    setSelectedCollection,
    selectedCollectionRef,
    currentBrowserScopeRef,
    lastGalleryRouteRef,
    browserSessionsRef,
    galleryScrollTopRef,
    images,
    setImages,
    imagesRef,
    totalCount,
    setTotalCount,
    nextCursor,
    setNextCursor,
    nextCursorRef,
    loadingImages,
    queryGeneration,
    galleryKey,
    selectedImage,
    setSelectedImage,
    selectedImageIds,
    setSelectedImageIds,
    selectedImageDetails,
    setSelectedImageDetails,
    selectedCollectionCardIds,
    clearLocateRequestRef,
    appliedFiltersBridgeRef,
    filterBridgeRef,
    collectionsBridgeRef,
    handleScrollToTop,
    handleScrollToTopHandled,
    resetImages,
    resetAfterCatalogRestore,
    loadMoreImages,
    saveCurrentBrowserSession,
    chooseCollection,
    navigate,
    openCollection,
    showCollections,
    handleGalleryScrollPosition,
  };
}
